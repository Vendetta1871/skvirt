#pragma once

#include <QAudioFormat>
#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QString>
#include <memory>

struct VoskModel;  // opaque handle from vosk_api.h (typedef struct VoskModel)

class QAudioSource;
class QIODevice;
class QTimer;

// Push-to-talk voice input decoded in-process by vosk-api: no server, no
// network. The recognition model for the active keyboard language is loaded
// lazily on the first dictation and released again once the panel has been
// hidden for a while, so its memory is only paid for while dictating. When no
// model for the current language is installed, availabilityChanged(false)
// keeps the UI hint hidden and start/stop degrade to a brief error note.
class VoiceInput : public QObject
{
    Q_OBJECT
public:
    explicit VoiceInput(QObject *parent = nullptr);
    ~VoiceInput() override;

    bool recording() const { return m_recording; }

    // The active fcitx input method ("keyboard-ru", …): picks the language of
    // the Vosk model. A loaded model that no longer matches is released.
    void setKeyboardIM(const QString &imName);

    // Whether a Vosk model for the current language is installed; the result
    // arrives via availabilityChanged. A plain filesystem check, cheap enough
    // to run on every panel show.
    void checkAvailability();
    // Human-readable reason why voice input is unavailable.
    QString unavailableReason() const;

    // Start capturing the default microphone. Returns false immediately when
    // there is no usable input device; otherwise recordingStarted() follows.
    bool startRecording();
    // Stop (after a short tail, so the last syllable isn't cut off) and hand
    // the clip to a worker thread for decoding: recordingStopped() fires right
    // away, the transcript arrives via recognized(), problems via failed().
    void stopRecording();
    // Stop and discard (gesture cancelled, panel hidden, …), including a
    // decode already running — no signals after.
    void cancelRecording();

    // Panel visibility: showing cancels a pending model unload, hiding arms
    // the idle timer that releases the model from memory.
    void panelShown();
    void panelHidden();

signals:
    void availabilityChanged(bool available);
    void recordingStarted();
    // The take is over (released, or the 2-minute cap hit); decoding follows.
    void recordingStopped();
    void recognized(const QString &text);
    void failed(const QString &message);

private:
    void finishCapture();
    void releaseSource();
    void releaseModel();       // drop the cached model (vosk refcounts it)
    void transcribeClip();     // decode on a worker thread
    QString modelPath() const; // directory of the model for the current language

    // Model cache shared with the decode worker. VoskModel itself is
    // refcounted by vosk (a live recognizer keeps it alive), so releasing it
    // here while a decode runs is safe; the shared_ptr keeps the cache object
    // alive until the worker is done with it.
    struct ModelCache {
        QMutex mutex;
        QString path;            // directory of the loaded model
        VoskModel *model = nullptr;
    };
    std::shared_ptr<ModelCache> m_modelCache;

    QAudioSource *m_source = nullptr;
    QIODevice *m_captureIo = nullptr;  // pull device handed out by m_source
    QByteArray m_pcm;                  // captured samples
    QAudioFormat m_format;             // what m_pcm was captured in
    QTimer *m_limitTimer;              // caps one take at 2 minutes
    QTimer *m_tailTimer;               // keeps capturing briefly after release
    QTimer *m_unloadTimer;             // releases the model while hidden
    bool m_recording = false;

    QString m_imName;      // active fcitx IM unique name, e.g. "keyboard-ru"
    QString m_langKey;     // model subdirectory for m_imName, e.g. "ru", "en"
    quint64 m_takeId = 0;  // identifies the latest take; stale results dropped
};