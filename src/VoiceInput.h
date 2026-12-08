#pragma once

#include <QAudioFormat>
#include <QByteArray>
#include <QObject>
#include <QString>

class QAudioSource;
class QIODevice;
class QTimer;
class QThread;
class VoskWorker;  // streaming vosk-api wrapper, owned by this (defined in .cpp)

// Push-to-talk voice input decoded in-process by vosk-api: no server, no
// network. Audio is streamed to a worker thread as it is captured, so the
// current utterance is decoded while you speak: finished utterances arrive as
// segment() signals, the unfinished one as partial() signals, and the tail is
// flushed with finished() when the take ends. The recognition model for the
// active keyboard language loads lazily on the first dictation and is released
// again once the panel has been hidden for a while, so its memory is only paid
// for while dictating. When no model for the current language is installed,
// availabilityChanged(false) keeps the UI hint hidden and start/stop degrade
// to a brief error note.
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
    // Stop (after a short tail, so the last syllable isn't cut off) and flush
    // the decoder: recordingStopped() fires right away, the last segment and
    // then finished() follow.
    void stopRecording();
    // Stop and discard (gesture cancelled, panel hidden, …), including a take
    // still being decoded — no signals of the cancelled take after.
    void cancelRecording();

    // Panel visibility: showing cancels a pending model unload, hiding arms
    // the idle timer that releases the model from memory.
    void panelShown();
    void panelHidden();

signals:
    void availabilityChanged(bool available);
    void recordingStarted();
    // The take is over (released, or the 2-minute cap hit); the decoder flushes
    // its tail and finished() follows.
    void recordingStopped();
    // Unstable transcription of the utterance currently being spoken; may
    // change or vanish before the utterance is finalized.
    void partial(const QString &text);
    // A finished utterance (a pause ended it, or the take ended): final, never
    // changes again.
    void segment(const QString &text);
    // The take's decoding is done; nothing more will arrive for it.
    void finished();
    void failed(const QString &message);

private:
    void finishCapture();
    void releaseSource();
    void releaseModel();       // drop the cached model (queued on the worker)
    QString modelPath() const; // directory of the model for the current language

    QThread *m_thread = nullptr;   // runs the vosk decoder
    VoskWorker *m_worker = nullptr;

    QAudioSource *m_source = nullptr;
    QIODevice *m_captureIo = nullptr;  // pull device handed out by m_source
    QByteArray m_leftover;             // incomplete trailing frame, kept until the next read
    QAudioFormat m_format;             // what the capture device hands us
    QTimer *m_limitTimer;              // caps one take at 2 minutes
    QTimer *m_tailTimer;               // keeps capturing briefly after release
    QTimer *m_unloadTimer;             // releases the model while hidden
    bool m_recording = false;

    QString m_imName;      // active fcitx IM unique name, e.g. "keyboard-ru"
    QString m_langKey;     // model subdirectory for m_imName, e.g. "ru", "en"
    quint64 m_takeId = 0;  // identifies the latest take; stale results dropped
};