#include "VoiceInput.h"

#include "skvirt.h"  // generated SkvirtSettings (kconfig_add_kcfg_files)

#include <vosk_api.h>

#include <QAudioDevice>
#include <QAudioSource>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMediaDevices>
#include <QStandardPaths>
#include <QThread>
#include <QtEndian>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <utility>

namespace {
// One take is capped so a stuck "hold" cannot record (and decode) forever.
constexpr int kMaxRecordMs = 120 * 1000;
// Capture keeps running this long after release: people let go of the key
// while still finishing the last syllable.
constexpr int kTailMs = 200;
// The model is released this long after the panel hid: long enough that
// re-showing the keyboard (or switching layouts back) doesn't reload it,
// short enough that an idle keyboard doesn't keep hundreds of MB around.
constexpr int kModelIdleUnloadMs = 60 * 1000;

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

// Parse one vosk result JSON ({"text": "…"} or {"partial": "…"}) into plain
// text.
QString jsonText(const char *json, const char *key)
{
    if (!json)
        return {};
    return QJsonDocument::fromJson(QByteArray(json)).object()
        .value(QLatin1String(key)).toString();
}

// Vosk's decode of pure noise is a pile of low-value "words"; nothing with a
// letter or digit in it was said.
bool isSpoken(const QString &text)
{
    return std::any_of(text.cbegin(), text.cend(),
                       [](QChar c) { return c.isLetterOrNumber(); });
}

// Convert captured samples to mono 16-bit LE Int16 at the capture rate —
// vosk resamples internally, so nothing else is touched. Downmixes and
// converts sample formats as needed; bytes of an incomplete trailing frame
// (fewer than fmt.bytesPerFrame()) are left in *leftover for the next call.
QByteArray toMonoInt16(const QByteArray &pcm, const QAudioFormat &fmt,
                       QByteArray *leftover)
{
    if (fmt.sampleRate() <= 0 || fmt.bytesPerFrame() <= 0) {
        leftover->clear();
        return {};
    }
    const qsizetype frameBytes = fmt.bytesPerFrame();
    const qsizetype completeFrames = pcm.size() / frameBytes;
    *leftover = pcm.mid(completeFrames * frameBytes);
    if (completeFrames == 0)
        return {};
    // The common case (the format was honoured while capturing) is a copy.
    if (fmt.channelCount() == 1 && fmt.sampleFormat() == QAudioFormat::Int16)
        return pcm.first(completeFrames * frameBytes);

    const int channels = qMax(1, fmt.channelCount());
    QByteArray out;
    out.reserve(int(completeFrames) * 2);
    for (qsizetype f = 0; f < completeFrames; ++f) {
        float sum = 0.f;
        for (int c = 0; c < channels; ++c) {
            const uchar *s = reinterpret_cast<const uchar *>(pcm.constData())
                             + f * frameBytes + c * fmt.bytesPerSample();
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
        const qint16 s = qBound(-32768, int(sum / channels * 32767.f), 32767);
        out.append(char(s & 0xff));
        out.append(char((s >> 8) & 0xff));
    }
    return out;
}
} // namespace

// Vosk decode worker: lives on VoiceInput's thread together with the model
// cache and the current recognizer, so every vosk call happens on that one
// thread and no locking is needed. All slots ignore calls of stale takes
// (a cancelled take's queued events must not touch the new one).
class VoskWorker : public QObject
{
    Q_OBJECT
public:
    explicit VoskWorker(QObject *parent = nullptr) : QObject(parent) {}
    ~VoskWorker() override
    {
        // Safety net; a properly ended take has freed both already.
        vosk_recognizer_free(m_rec);
        vosk_model_free(m_model);
    }

    // VoiceInput counts the bytes it has posted for decoding but the worker
    // hasn't consumed yet; called from VoiceInput's thread, atomics only.
    void addPending(qsizetype bytes) { m_pending.fetch_add(bytes, std::memory_order_relaxed); }

signals:
    void partial(quint64 take, const QString &text);
    void segment(quint64 take, const QString &text);
    void finished(quint64 take);
    void failed(quint64 take, const QString &message);

public slots:
    void begin(quint64 take, const QString &modelPath, int sampleRate);
    void feed(quint64 take, const QByteArray &pcm);
    void finish(quint64 take);
    void abort(quint64 take);
    void releaseModel();

private:
    void maybePartial();

    VoskModel *m_model = nullptr;
    QString m_modelPath;        // directory of the loaded model
    VoskRecognizer *m_rec = nullptr;
    quint64 m_take = 0;         // take currently being decoded
    QByteArray m_buffer;        // fed-but-unprocessed samples
    int m_sampleRate = 16000;
    int m_pieceBytes = 3200;    // 100 ms of 16-bit mono
    std::atomic<qsizetype> m_pending{0};
    QString m_lastPartial;      // last partial emitted, for change filtering
    QElapsedTimer m_partialClock;  // paces the partial requests to 100 ms
};

void VoskWorker::begin(quint64 take, const QString &modelPath, int sampleRate)
{
    m_take = take;
    m_buffer.clear();
    m_lastPartial.clear();
    m_partialClock.restart();
    // Lazy load: the first dictation in this language pays for it, later ones
    // reuse the model.
    if (!m_model || m_modelPath != modelPath) {
        if (m_model)
            vosk_model_free(m_model);
        m_model = vosk_model_new(modelPath.toUtf8().constData());
        m_modelPath = m_model ? modelPath : QString();
        if (!m_model) {
            emit failed(take, QStringLiteral("could not load the Vosk model from %1")
                            .arg(modelPath));
            return;
        }
    }
    m_sampleRate = sampleRate > 0 ? sampleRate : 16000;
    m_pieceBytes = m_sampleRate / 10 * 2;  // 100 ms of 16-bit mono
    // Vosk resamples internally, so the device's real rate is passed through.
    // The recognizer holds a reference on the model, so it stays alive even
    // if the model is released from under us meanwhile.
    m_rec = vosk_recognizer_new(m_model, float(m_sampleRate));
    if (!m_rec) {
        emit failed(take, QStringLiteral("could not start a Vosk recognizer"));
        return;
    }
}

void VoskWorker::feed(quint64 take, const QByteArray &pcm)
{
    m_pending.fetch_sub(pcm.size(), std::memory_order_relaxed);
    if (take != m_take || !m_rec)
        return;  // stale take, or the take is already over
    m_buffer.append(pcm);

    const char *data = m_buffer.constData();
    qsizetype off = 0;
    while (m_buffer.size() - off >= m_pieceBytes) {
        // 1 back means the endpointer saw enough silence: the utterance is
        // complete and never changes again — emit it (a take may contain
        // pauses) and keep going.
        if (vosk_recognizer_accept_waveform(m_rec, data + off, m_pieceBytes) == 1) {
            const QString text =
                jsonText(vosk_recognizer_result(m_rec), "text").simplified();
            if (isSpoken(text))
                emit segment(take, text);
            m_lastPartial.clear();  // the utterance it belonged to is gone
        }
        off += m_pieceBytes;
    }
    m_buffer.remove(0, int(off));
    maybePartial();
}

void VoskWorker::maybePartial()
{
    if (!m_rec)
        return;
    // Only when decoding has caught up (less than one piece still queued) and
    // at most every 100 ms: partial work is shed automatically if decoding
    // falls behind.
    if (m_pending.load(std::memory_order_relaxed) >= m_pieceBytes)
        return;
    if (m_partialClock.isValid() && m_partialClock.elapsed() < 100)
        return;
    m_partialClock.restart();
    const QString text =
        jsonText(vosk_recognizer_partial_result(m_rec), "partial").simplified();
    if (text != m_lastPartial) {
        m_lastPartial = text;
        emit partial(m_take, text);
    }
}

void VoskWorker::finish(quint64 take)
{
    if (take != m_take)
        return;  // stale take: its cancel already dropped everything
    if (m_rec) {
        // Decode what is left, then flush the pipeline: the last utterance,
        // cut off by the release, only comes out with FinalResult.
        if (!m_buffer.isEmpty())
            vosk_recognizer_accept_waveform(m_rec, m_buffer.constData(),
                                            m_buffer.size());
        m_buffer.clear();
        const QString text =
            jsonText(vosk_recognizer_final_result(m_rec), "text").simplified();
        if (isSpoken(text))
            emit segment(take, text);
        vosk_recognizer_free(m_rec);
        m_rec = nullptr;
    }
    emit finished(take);
}

void VoskWorker::abort(quint64 take)
{
    if (take != m_take)
        return;  // a newer take owns the recognizer now
    if (m_rec) {
        vosk_recognizer_free(m_rec);
        m_rec = nullptr;
    }
    m_buffer.clear();
    m_lastPartial.clear();
}

void VoskWorker::releaseModel()
{
    if (!m_model)
        return;
    // Refcounted by vosk: a live recognizer holds its own reference and keeps
    // the memory alive until it finishes.
    vosk_model_free(m_model);
    m_model = nullptr;
    m_modelPath.clear();
    qDebug() << "skvirt: voice input: released the Vosk model";
}

VoiceInput::VoiceInput(QObject *parent) : QObject(parent)
{
    // Vosk/Kaldi log chatter at info level by default; a keyboard app has no
    // use for it (real errors still come through return values).
    vosk_set_log_level(-1);

    m_thread = new QThread(this);
    m_thread->setObjectName(QStringLiteral("skvirt-vosk"));
    m_worker = new VoskWorker();
    m_worker->moveToThread(m_thread);
    m_thread->start();

    // Stale-take filtering: signals of a cancelled take are dropped here, so
    // the controller never sees them.
    connect(m_worker, &VoskWorker::partial, this, [this](quint64 take, const QString &text) {
        if (take == m_takeId)
            emit partial(text);
    });
    connect(m_worker, &VoskWorker::segment, this, [this](quint64 take, const QString &text) {
        if (take == m_takeId)
            emit segment(text);
    });
    connect(m_worker, &VoskWorker::finished, this, [this](quint64 take) {
        if (take == m_takeId)
            emit finished();
    });
    connect(m_worker, &VoskWorker::failed, this, [this](quint64 take, const QString &message) {
        if (take != m_takeId)
            return;
        // Nothing of this take can be decoded: stop capturing right away
        // instead of recording into the void until the key is released.
        cancelRecording();
        emit failed(message);
    });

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
    // Queued ahead of the quit event, so the model is released before the
    // worker thread goes away.
    releaseModel();
    m_thread->quit();
    m_thread->wait();
    delete m_worker;  // no event loop left to deleteLater on
    m_worker = nullptr;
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
    format.setSampleRate(16000);   // vosk's native rate: cheapest capture
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    if (!device.isFormatSupported(format))
        format = device.preferredFormat();  // converted in toMonoInt16()

    m_source = new QAudioSource(device, format, this);
    m_leftover.clear();

    m_captureIo = m_source->start();  // pull mode: we read() as data arrives
    if (!m_captureIo) {
        qWarning() << "skvirt: voice input: failed to start audio capture";
        delete m_source;
        m_source = nullptr;
        return false;
    }

    m_format = format;
    m_recording = true;
    // This take's id: cancels anything still queued from an earlier take and
    // tags every event posted for this one.
    const quint64 take = ++m_takeId;
    connect(m_captureIo, &QIODevice::readyRead, this, [this, take] {
        QByteArray raw = m_captureIo->readAll();
        raw.prepend(std::exchange(m_leftover, QByteArray()));
        const QByteArray mono = toMonoInt16(raw, m_format, &m_leftover);
        if (mono.isEmpty())
            return;
        m_worker->addPending(mono.size());
        QMetaObject::invokeMethod(m_worker, &VoskWorker::feed, Qt::QueuedConnection,
                                  quint64(take), QByteArray(mono));
    });
    QMetaObject::invokeMethod(m_worker, &VoskWorker::begin, Qt::QueuedConnection,
                              quint64(take), QString(modelPath()), int(format.sampleRate()));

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
    QByteArray raw = m_captureIo->readAll();  // still buffered: the last bit of speech
    raw.prepend(std::exchange(m_leftover, QByteArray()));
    const QByteArray mono = toMonoInt16(raw, m_format, &m_leftover);
    releaseSource();
    if (!mono.isEmpty()) {
        m_worker->addPending(mono.size());
        QMetaObject::invokeMethod(m_worker, &VoskWorker::feed, Qt::QueuedConnection,
                                  quint64(m_takeId), QByteArray(mono));
    }
    QMetaObject::invokeMethod(m_worker, &VoskWorker::finish, Qt::QueuedConnection,
                              quint64(m_takeId));
}

void VoiceInput::cancelRecording()
{
    m_recording = false;
    m_limitTimer->stop();
    m_tailTimer->stop();
    if (m_source)  // recording, or still in the tail
        releaseSource();
    m_leftover.clear();
    const quint64 take = m_takeId;
    ++m_takeId;  // any queued result of this take delivers to nobody
    QMetaObject::invokeMethod(m_worker, &VoskWorker::abort, Qt::QueuedConnection,
                              quint64(take));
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
    // The model lives on the worker thread; drop it there (vosk refcounts it,
    // a live recognizer keeps the memory alive until it finishes).
    if (m_worker)
        QMetaObject::invokeMethod(m_worker, &VoskWorker::releaseModel,
                                  Qt::QueuedConnection);
}

#include "VoiceInput.moc"  // AUTOMOC: moc output for the VoskWorker in this file