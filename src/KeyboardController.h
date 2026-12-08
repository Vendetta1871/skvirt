#pragma once

#include "LayoutGenerator.h"

#include <QList>
#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QVariantList>
#include <memory>

class UinputKeyboard;
class InputMonitor;
class KWinVk;
class FcitxIm;
class SuggestionEngine;
class VoiceInput;

// Physical key info: evdev keycode and whether Shift is held to produce the
// character.
struct PhysKey { int keycode; bool shift; };

// QML singleton — turns key taps into fcitx5 key events over D-Bus.
class KeyboardController : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool panelVisible READ panelVisible NOTIFY panelVisibleChanged)
    // Output the panel is (to be) shown on — the screen of the event that
    // summoned it; empty lets the compositor choose. Set before
    // panelVisibleChanged fires for a show.
    Q_PROPERTY(QString panelScreen READ panelScreen NOTIFY panelVisibleChanged)
    Q_PROPERTY(bool shiftActive READ shiftActive NOTIFY shiftActiveChanged)
    Q_PROPERTY(bool capsLock READ capsLock NOTIFY capsLockChanged)
    Q_PROPERTY(bool symbolMode READ symbolMode NOTIFY symbolModeChanged)
    // Latched Mac modifiers (⌃ ⌥ ⌘): armed by a tap, held around the next
    // key and released again, exactly like the one-shot Shift.
    Q_PROPERTY(bool controlActive READ controlActive NOTIFY modifiersChanged)
    Q_PROPERTY(bool optionActive READ optionActive NOTIFY modifiersChanged)
    Q_PROPERTY(bool commandActive READ commandActive NOTIFY modifiersChanged)
    Q_PROPERTY(QString layout READ layout NOTIFY layoutChanged)
    Q_PROPERTY(QString layoutLabel READ layoutLabel NOTIFY layoutChanged)
    Q_PROPERTY(QStringList suggestions READ suggestions NOTIFY suggestionsChanged)
    // Voice input (Vosk): "idle" | "recording" | "processing" | "error".
    // voiceMessage carries the detail text for the error state.
    Q_PROPERTY(QString voiceState READ voiceState NOTIFY voiceStateChanged)
    Q_PROPERTY(QString voiceMessage READ voiceMessage NOTIFY voiceStateChanged)
    // Whether a Vosk model for the active keyboard language is installed.
    Q_PROPERTY(bool voiceAvailable READ voiceAvailable NOTIFY voiceAvailableChanged)
    // Typing rows generated from the active IM's xkb layout (4 rows of
    // [keyName, label, shiftLabel, width]: number row + the three letter
    // rows); empty when the active IM is not a keyboard-* IM or generation
    // failed — QML falls back to hardcoded rows.
    Q_PROPERTY(QVariantList generatedRows READ generatedRows NOTIFY layoutChanged)

public:
    explicit KeyboardController(QObject *parent = nullptr);
    ~KeyboardController() override;

    bool panelVisible() const { return m_visible; }
    QString panelScreen() const { return m_panelScreen; }
    bool shiftActive() const { return m_shift; }
    bool capsLock() const { return m_capsLock; }
    bool symbolMode() const { return m_symbolMode; }
    bool controlActive() const { return m_control; }
    bool optionActive() const { return m_option; }
    bool commandActive() const { return m_command; }
    QString layout() const { return m_layout; }
    QString layoutLabel() const { return m_layoutLabel; }
    QStringList suggestions() const { return m_suggestions; }
    QString voiceState() const { return m_voiceState; }
    QString voiceMessage() const { return m_voiceMessage; }
    bool voiceAvailable() const { return m_voiceAvailable; }
    QVariantList generatedRows() const { return m_generatedRows; }

    // Printable key: send the resolved character (case/symbol already applied in QML).
    Q_INVOKABLE void commitText(const QString &text);
    // Positional key from a generated layout: keyName is the US-position name
    // ("q", "[", ";", …), shifted is the effective shift state, producedChar
    // is the label QML displayed (used only to keep the word buffer in sync).
    Q_INVOKABLE void commitKeyAt(const QString &keyName, bool shifted, const QString &producedChar);
    // Named control key: backspace/enter/tab/escape/delete/space/up/down/left/right.
    Q_INVOKABLE void sendSpecial(const QString &name);
    Q_INVOKABLE void toggleShift();
    // Arm/disarm one latched modifier: "control", "option" or "command".
    Q_INVOKABLE void toggleModifier(const QString &name);
    Q_INVOKABLE void toggleCapsLock();
    Q_INVOKABLE void toggleSymbolMode();
    // Switch fcitx5 to the next input method configured in the current group.
    Q_INVOKABLE void cycleLayout();
    // Accept suggestion #index from the bar: completes the word (hunspell
    // backend) or commits the hanzi candidate (pinyin backend).
    Q_INVOKABLE void commitSuggestion(int index);
    // Manual hide: drops touch mode so the panel doesn't immediately reappear.
    Q_INVOKABLE void hidePanel();
    // Manual toggle (tray icon): shows the panel even when the auto engine
    // wouldn't (no touch activity, tablet-mode gate), hides it otherwise.
    Q_INVOKABLE void togglePanel();
    // Voice input gesture on the space bar (tap, then press-and-hold):
    // start/stop dictation. With the fcitx5-commit addon the current phrase
    // shows as a live preedit and finished phrases are committed; otherwise
    // each finished phrase is inserted as soon as Vosk finalizes it. Cancel
    // discards the take (committed phrases stay).
    Q_INVOKABLE void startVoiceInput();
    Q_INVOKABLE void stopVoiceInput();
    Q_INVOKABLE void cancelVoiceInput();

signals:
    void panelVisibleChanged();
    void shiftActiveChanged();
    void capsLockChanged();
    void symbolModeChanged();
    void modifiersChanged();
    void layoutChanged();
    void suggestionsChanged();
    void voiceStateChanged();
    void voiceAvailableChanged();

private:
    void initBackend();
    // Evdev keycodes of the currently latched modifiers, and their release
    // after a key has been sent with them.
    QList<int> heldModifiers() const;
    void clearModifiers();
    void setVisible(bool v);
    // Regenerate m_generatedRows for the active IM (keyboard-* only).
    void regenerateLayout();

    // Current-word buffer feeding the SuggestionEngine.
    void updateWordBuffer(QChar committed);
    // Text no key on the active layout produces: one fcitx5-commit commit
    // when the addon is there, else fcitx5's unicode addon per character.
    void commitUnicode(const QString &text);
    void refreshSuggestions();

    // Voice input: state machine + live preedit / segment insertion.
    void setVoiceState(const QString &state, const QString &message = {});
    void voiceError(const QString &message);
    void typeRecognizedText(const QString &text);
    // Drop the voice preedit if one is shown (a key/commit path is about to
    // run: the engine and the field must not mix preedit with typed text).
    void clearVoicePreedit();

    // Auto show/hide decision engine (Windows-like touch behaviour).
    void showKeyboard();   // map + ensure fcitx VK backend loaded for key routing
    void hideKeyboard();   // unmap + tell fcitx
    void onTouchActivity(const QString &sysName);
    void onPointerActivity();
    void onTabletModeChanged(bool tabletMode);
    void onFieldFocusChanged(bool focused);
    // Output a touch/pen device sits on, as KWin maps it (cached per device).
    QString screenForTouchDevice(const QString &sysName);

    std::unique_ptr<UinputKeyboard> m_kbd;
    std::unique_ptr<InputMonitor> m_input;
    std::unique_ptr<KWinVk> m_kwin;
    std::unique_ptr<FcitxIm> m_fcitx;
    std::unique_ptr<SuggestionEngine> m_engine;
    std::unique_ptr<VoiceInput> m_voice;

    LayoutGenerator m_layoutGen;
    QVariantList m_generatedRows;
    // Character -> key on the active keyboard-* layout, built from
    // m_generatedRows for typing whole strings (voice input); empty for
    // pinyin & co.
    QHash<QChar, PhysKey> m_layoutKeys;

    QString m_word;              // current-word buffer (capped, see updateWordBuffer)
    QStringList m_suggestions;

    QString m_voiceState = QStringLiteral("idle");
    QString m_voiceMessage;      // detail text of the "error" state
    bool m_voiceAvailable = false;
    // Live dictation state: whether the current take shows its preedit via
    // the addon (false = each finished phrase is inserted directly), how many
    // phrases it has committed so far (for the space-between-phrases rule),
    // and the preedit text currently shown (empty = none).
    bool m_voiceLive = false;
    int m_voiceSegments = 0;
    QString m_voicePreedit;

    bool m_visible = false;
    bool m_shift = false;
    bool m_capsLock = false;
    bool m_symbolMode = false;
    bool m_control = false;   // ⌃ latched
    bool m_option = false;    // ⌥ latched
    bool m_command = false;   // ⌘ latched
    QString m_layout;       // active IM unique name, e.g. "keyboard-ru"
    QString m_layoutLabel;  // its short display code, e.g. "ru"

    // Engine state.
    bool m_touchMode = false;    // most recent interaction was a finger/pen, not a mouse
    bool m_fieldFocused = false; // KWin reports an editable client is focused
    bool m_tabletMode = false;   // SW_TABLET_MODE switch position from InputMonitor

    // Where the panel appears: on the screen of the event that summoned it,
    // not on KWin's active output, which follows the pointer — a finger on
    // the laptop panel must not pop the keyboard onto the monitor the mouse
    // happens to rest on. m_eventScreen is the screen of the latest
    // finger/pen contact; a pointer event clears it, and a show then asks
    // KWin for its active output (the pointer's screen) instead.
    QString m_eventScreen;
    QString m_panelScreen;                      // screen of the current/last show
    QHash<QString, QString> m_touchDeviceScreens; // evdev sysName -> output name
};
