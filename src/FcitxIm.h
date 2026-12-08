#pragma once

#include <QObject>
#include <QHash>
#include <QStringList>

// Talks to fcitx5's Controller1 D-Bus interface to read and switch the
// active input method. skvirt reads the group's IM list on demand so the
// language key always reflects however fcitx5 is actually configured
// (whatever IMs the user has enabled in their current group), and always
// explicitly SetCurrentIM's rather than relying on fcitx5's own Toggle, so
// skvirt stays the single source of truth for which IM is active.
class FcitxIm : public QObject
{
    Q_OBJECT
public:
    explicit FcitxIm(QObject *parent = nullptr);

    // Ordered unique IM names configured in the current group, e.g.
    // ["keyboard-us", "keyboard-ru", "pinyin"].
    QStringList groupInputMethods() const;

    // Currently active unique IM name (e.g. "keyboard-ru").
    QString currentIM() const;

    // Short display code for a unique IM name (e.g. "en", "ru", "拼"), taken
    // from fcitx5's own AvailableInputMethods() label field. Lazily fetches
    // and caches the full system IM list on first call.
    QString shortLabel(const QString &uniqueName);

    // xkb layout backing a keyboard-* IM: the group's layout override when
    // fcitx5 sets one, else the suffix of the "keyboard-XX" unique name.
    // {} for non-keyboard IMs (pinyin, …).
    QString layoutForIM(const QString &uniqueName) const;

    // Fire-and-forget switch; does not wait for fcitx5 to finish applying it.
    void setCurrentIM(const QString &uniqueName);

    // Insert `text` into the focused field in one piece, as an input method
    // commit — layout-independent, no key events. Needs the fcitx5-commit
    // addon (https://github.com/Vendetta1871/fcitx5-commit); false when it
    // isn't installed or no field has fcitx focus, so callers fall back to
    // typing keys.
    bool commitString(const QString &text) const;

    // Outcome of a SetPreedit call.
    enum class PreeditReply {
        Ok,          // the preedit is shown (or cleared, for empty text)
        Refused,     // the addon refused: no focus, or focus moved mid-take
        Unsupported, // no addon with SetPreedit (old or missing)
    };

    // Show `text` as an IME preedit (underlined composing text) on the
    // focused input context; empty text clears it. Blocking (500 ms cap like
    // commitString); used once at take start as the live-mode probe.
    PreeditReply setPreedit(const QString &text) const;

    // Fire-and-forget SetPreedit for the frequent live updates: keeps the GUI
    // thread free and, because calls on one connection are delivered in
    // order, can't be overtaken by a later blocking CommitString. Emits
    // preeditRefused() when the addon refuses or errors out.
    void setPreeditAsync(const QString &text);

signals:
    // SetPreedit was refused or failed — the focused field went away.
    void preeditRefused();

private:
    void ensureLabelCache();

    QHash<QString, QString> m_labelCache;
    bool m_labelCacheLoaded = false;
};
