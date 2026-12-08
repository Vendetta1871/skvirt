#include "VoiceInput.h"

#include "skvirt.h"  // generated SkvirtSettings (kconfig_add_kcfg_files)

#include <vosk_api.h>

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSource>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QMediaDevices>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QtConcurrent>
#include <QtEndian>
#include <QTimer>
#include <QVector>

#include <algorithm>
#include <utility>

namespace {
// One take is capped so a stuck "hold" cannot record (and decode) forever.
constexpr int kMaxRecordMs = 120 * 1000;
// Capture keeps running this long after release: people let go of the key
// while still finishing the last syllable.
constexpr int kTailMs = 200;
// Clips shorter than this are silence/accidental releases: skip decoding.
constexpr qreal kMinClipSeconds = 0.3;
// The model is released this long after the panel hid: long enough that
// re-showing the keyboard (or switching layouts back) doesn't reload it,
// short enough that an idle keyboard doesn't keep hundreds of MB around.
constexpr int kModelIdleUnloadMs = 60 * 1000;
// Vosk wants 16 kHz mono 16-bit PCM; feed it one second at a time.
constexpr int kChunkBytes = 32000;

// Result of one decoded take, produced on the worker thread.
struct Transcript {
    QString text;
    QString error;
};

// fcitx IM unique name -> name of the model subdirectory for that language.
// "keyboard-ru" -> "ru"; the English layouts share one model. The pinyin IM
// types Chinese, so it maps to the Chinese model. Anything else keeps its own
// suffix: a layout can get voice input by naming its model directory after it.
QString languageKeyForIM(const QString &imName)
{
    QString key = imName.section(QLatin1Char('-'), -1).toLower();
    if (key == QLatin1String("us") || key == QLatin1String("gb"))
        key = QLatin1String("en");
    else if (key == QLatin1String("pinyin"))
        key = QLatin1String("cn");
    return key;
}

// Parse one vosk result JSON ({"text": "…"}) into plain text.
QString resultText(const char *json)
{
    if (!json)
        return {};
    return QJsonDocument::fromJson(QByteArray(json)).object()
        .value(QStringLiteral("text")).toString();
}

// Vosk's decode of pure noise is a pile of low-value "words"; nothing with a
// letter or digit in it was said.
bool isSpoken(const QString &text)
{
    return std::any_of(text.cbegin(), text.cend(),
                       [](QChar c) { return c.isLetterOrNumber(); });
}

// Convert captured samples to what vosk needs: 16 kHz, mono, 16-bit LE. The
// common case (the format was honoured while capturing) is a plain copy;
// anything else is downmixed and linearly resampled — good enough for speech.
QByteArray toVoskPcm(QByteArray pcm, const QAudioFormat &fmt)
{
    constexpr int kRate = 16000;
    if (fmt.sampleRate() == kRate && fmt.channelCount() == 1
        && fmt.sampleFormat() == QAudioFormat::Int16)
        return pcm;
    if (fmt.sampleRate() <= 0 || fmt.bytesPerFrame() <= 0)
        return {};

    const int channels = qMax(1, fmt.channelCount());
    const int frames = int(pcm.size() / fmt.bytesPerFrame());
    QVector<float> mono(frames);
    for (int f = 0; f < frames; ++f) {
        float sum = 0.f;
        for (int c = 0; c < channels; ++c) {
            const uchar *s = reinterpret_cast<const uchar *>(pcm.constData())
                             + f * fmt.bytesPerFrame() + c * fmt.bytesPerSample();
            float v = 0.f;
            switch (fmt.sampleFormat()) {
            case QAudioFormat::Int16:
                v = qFromLittleEndian<qint16>(s) / 32768.f;
                break;
            case QAudioFormat::Int32:
                v = qFromLittleEndian<qint32>(s) / 2147483648.f;
                break;
            case QAudioFormat::UInt8:
                v = (float(*s) - 128.f) / 128.f;
                break;
            case QAudioFormat::Float:
                v = qFromLittleEndian<float>(s);
                break;
            default:
                break;
            }
            sum += v;
        }
        mono[f] = sum / channels;
    }

    const qreal ratio = qreal(fmt.sampleRate()) / kRate;
    const int outFrames = int(frames / ratio);
    QByteArray out;
    out.reserve(outFrames * 2);
    for (int i = 0; i < outFrames; ++i) {
        const qreal pos = i * ratio;
        const int i0 = int(pos);
        const qreal frac = pos - i0;
        const float a = mono[i0];
        const float b = mono[qMin(i0 + 1, frames - 1)];
        const qint16 s = qBound(-32768, int((a + (b - a) * frac) * 32767.f), 32767);
        out.append(char(s & 0xff));
        out.append(char((s >> 8) & 0xff));
    }
    return out;
}
} // namespace

VoiceInput::VoiceInput(QObject *parent) : QObject(parent)
{
    // Vosk/Kaldi log chatter at info level by default; a keyboard app has no
    // use for it (real errors still come through return values).
    vosk_set_log_level(-1);

    m_modelCache = std::make_shared<ModelCache>();
    m_limitTimer = new QTimer(this);
    m_limitTimer->setSingleShot(true);
    m_limitTimer->setInterval(kMaxRecordMs);
    connect(m_limitTimer, &QTimer::timeout, this, &VoiceInput::stopRecording);
    m_tailTimer = new QTimer(this);
    m_tailTimer->setSingleShot(true);
    m_tailTimer->setInterval(kTailMs);
    connect(m_tailTimer, &QTimer::timeout, this, &VoiceInput::finishCapture);
    m_unloadTimer = new QTimer(this);
    m_unloadTimer->setSingleShot(true);
    m_unloadTimer->setInterval(kModelIdleUnloadMs);
    connect(m_unloadTimer, &QTimer::timeout, this, &VoiceInput::releaseModel);
}

VoiceInput::~VoiceInput()
{
    cancelRecording();
    // A decode worker may still hold a reference; vosk keeps the model alive
    // until it lets go, so this only drops our own.
    releaseModel();
}

void VoiceInput::setKeyboardIM(const QString &imName)
{
    if (m_imName == imName)
        return;
    m_imName = imName;
    const QString lang = languageKeyForIM(imName);
    if (lang != m_langKey) {
        m_langKey = lang;
        releaseModel();  // the loaded model no longer matches the keyboard
    }
    checkAvailability();
}

void VoiceInput::checkAvailability()
{
    // Fresh from the config file so edits from System Settings apply
    // without a restart.
    SkvirtSettings::self()->load();
    const QString path = modelPath();
    // A vosk model directory: the acoustic model plus a decoding graph.
    const bool ok = QFileInfo::exists(path + QStringLiteral("/am/final.mdl"))
        && (QFileInfo::exists(path + QStringLiteral("/graph/HCLG.fst"))
            || QFileInfo::exists(path + QStringLiteral("/graph/HCLr.fst"))
            || QFileInfo::exists(path + QStringLiteral("/graph/Gr.fst")));
    emit availabilityChanged(ok);
}

QString VoiceInput::unavailableReason() const
{
    if (m_langKey.isEmpty())
        return QStringLiteral("no keyboard language selected yet");
    return QStringLiteral("no Vosk model for \"%1\" in %2 — install one and "
                          "try again")
        .arg(m_langKey, modelPath());
}

QString VoiceInput::modelPath() const
{
    QString base = SkvirtSettings::self()->voskModelDir().trimmed();
    if (base.isEmpty()) {
        base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
               + QStringLiteral("/skvirt/vosk-models");
    } else if (base.startsWith(QLatin1Char('~'))) {
        base.replace(0, 1, QDir::homePath());
    }
    return base + QLatin1Char('/') + m_langKey;
}

bool VoiceInput::startRecording()
{
    if (m_recording)
        return true;

    const QAudioDevice device = QMediaDevices::defaultAudioInput();
    if (device.isNull()) {
        qWarning() << "skvirt: voice input: no audio input device";
        return false;
    }

    QAudioFormat format;
    format.setSampleRate(16000);   // vosk's native rate: no resampling later
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format))
        format = device.preferredFormat();  // converted in toVoskPcm()

    m_source = new QAudioSource(device, format, this);
    m_pcm.clear();
    m_pcm.reserve(format.bytesForDuration(qint64(kMaxRecordMs) * 1000));

    m_captureIo = m_source->start();  // pull mode: we read() as data arrives
    if (!m_captureIo) {
        qWarning() << "skvirt: voice input: failed to start audio capture";
        delete m_source;
        m_source = nullptr;
        return false;
    }
    connect(m_captureIo, &QIODevice::readyRead, this, [this] {
        m_pcm.append(m_captureIo->readAll());
    });

    m_format = format;
    m_recording = true;
    m_limitTimer->start();
    emit recordingStarted();
    return true;
}

void VoiceInput::stopRecording()
{
    if (!m_recording)
        return;
    m_recording = false;
    m_limitTimer->stop();
    m_tailTimer->start();  // finishCapture() once the tail is in
    emit recordingStopped();
}

void VoiceInput::finishCapture()
{
    m_pcm.append(m_captureIo->readAll());  // still buffered: the last bit of speech
    releaseSource();

    const qreal seconds = m_format.durationForBytes(m_pcm.size()) / 1e6;
    if (seconds < kMinClipSeconds) {
        m_pcm.clear();
        emit recognized(QString());  // too short: nothing to decode
        return;
    }
    transcribeClip();
}

void VoiceInput::cancelRecording()
{
    m_recording = false;
    m_limitTimer->stop();
    m_tailTimer->stop();
    if (m_source)  // recording, or still in the tail
        releaseSource();
    m_pcm.clear();
    ++m_takeId;  // any decode still running delivers to nobody
}

void VoiceInput::panelShown()
{
    m_unloadTimer->stop();  // the model may come back in use any moment
}

void VoiceInput::panelHidden()
{
    m_unloadTimer->start();  // releaseModel() once the idle time is up
}

void VoiceInput::releaseSource()
{
    m_source->stop();
    delete m_source;
    m_source = nullptr;
    m_captureIo = nullptr;
}

void VoiceInput::releaseModel()
{
    QMutexLocker locker(&m_modelCache->mutex);
    if (!m_modelCache->model)
        return;
    // Refcounted by vosk: a decode still running holds its own reference and
    // keeps the memory alive until it finishes.
    vosk_model_free(m_modelCache->model);
    m_modelCache->model = nullptr;
    m_modelCache->path.clear();
    qDebug() << "skvirt: voice input: released the Vosk model";
}

void VoiceInput::transcribeClip()
{
    // Fresh from the config file so edits from System Settings apply
    // without a restart.
    SkvirtSettings::self()->load();

    const QByteArray pcm = toVoskPcm(std::move(m_pcm), m_format);
    m_pcm.clear();
    const QString path = modelPath();
    const quint64 take = ++m_takeId;
    auto cache = m_modelCache;  // keeps the cache alive while the worker runs

    auto *watcher = new QFutureWatcher<Transcript>(this);
    connect(watcher, &QFutureWatcher<Transcript>::finished, this,
            [this, watcher, take] {
        const Transcript t = watcher->result();
        watcher->deleteLater();
        if (take != m_takeId)
            return;  // cancelled (or superseded) while decoding
        if (!t.error.isEmpty()) {
            emit failed(t.error);
            return;
        }
        emit recognized(isSpoken(t.text) ? t.text : QString());
    });

    watcher->setFuture(QtConcurrent::run(
        [cache, path, pcm]() -> Transcript {
            VoskModel *model = nullptr;
            {
                QMutexLocker locker(&cache->mutex);
                if (!cache->model || cache->path != path) {
                    // Lazy load: the first dictation in this language pays
                    // for it, later ones reuse the model.
                    if (cache->model)
                        vosk_model_free(cache->model);
                    cache->model = vosk_model_new(path.toUtf8().constData());
                    cache->path = cache->model ? path : QString();
                    if (!cache->model)
                        return {QString(), QStringLiteral(
                                      "could not load the Vosk model from %1")
                                      .arg(path)};
                }
                model = cache->model;
            }
            // The recognizer holds a reference on the model, so it stays
            // alive even if it is released from under us meanwhile.
            VoskRecognizer *rec = vosk_recognizer_new(model, 16000);
            if (!rec)
                return {QString(),
                        QStringLiteral("could not start a Vosk recognizer")};

            QString text;
            const char *data = pcm.constData();
            for (qsizetype off = 0; off < pcm.size(); off += kChunkBytes) {
                const int n = int(std::min(qsizetype(kChunkBytes), pcm.size() - off));
                // 1 back means the endpointer saw enough silence: the
                // utterance is complete — collect it and keep going (a take
                // may contain pauses).
                if (vosk_recognizer_accept_waveform(rec, data + off, n) == 1)
                    text += resultText(vosk_recognizer_result(rec));
            }
            // Flush the pipeline: the last utterance, cut off by the release,
            // only comes out with FinalResult.
            text += resultText(vosk_recognizer_final_result(rec));
            vosk_recognizer_free(rec);
            return {text.simplified(), {}};
        }));
}