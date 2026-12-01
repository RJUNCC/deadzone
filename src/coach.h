#pragma once

#include <QHash>
#include <QJsonObject>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include "curves.h"

// Tune by feel: set questions about how the controller feels, turned into
// small changes to a trial copy of the player's profile and refined over
// timed rounds of play. The first nudges are big enough to feel; a nudge
// halves whenever an answer reverses the last one ("too slow" after "too
// twitchy"), so a few rounds settle on what feels right.
//
// It knows nothing about the window, the controller, or the game: the
// backend asks it for questions, hands it answers and the profile, and
// applies the changes it returns.
class Coach {
public:
    enum Stage { Idle, Intake, Ready, Playing, FollowUp, Done };

    // A change to one of deadzone's settings, by its dotted key.
    struct Change {
        QString key;
        double from = 0, to = 0;
        QString why;
    };
    // A Rocket League setting the player types in themselves: deadzone,
    // dodge, steering, or aerial, as Backend's in-game settings name them.
    struct Tip {
        QString key;
        double from = 0, to = 0;
        QString why;
        bool done = false;
    };
    // What the round's session check measured; -1 where it saw too little.
    struct Measured {
        double leftDrift = -1;
    };

    Stage stage() const { return m_stage; }
    int round() const { return m_round; }

    // Idle or Done to Intake, forgetting any earlier tune.
    void start();
    // Just measure: no questions, straight to Ready with an unchanged trial.
    // After a round, what was measured is offered as changes to tick, and
    // the follow-up can still turn it into a tune by feel.
    void startMeasure();
    // "feel" or "measure", for the window and the history.
    QString mode() const { return m_mode; }

    // What the round's session check suggests, each {text, why, settings:
    // {key: value}} as Session::suggestions gives them. Offered in the
    // follow-up; only the ones the player ticks become changes.
    void setMeasured(const QVariantList &suggestions);
    void pickMeasured(int index, bool picked);
    QVariantList measured() const { return m_measured; }
    // Back to Idle, forgetting everything.
    void cancel();

    // The questions for this stage that apply given the answers so far,
    // each {id, text, multi, options: [{id, label}]}.
    QVariantList questions() const;
    // A question's answer: an option id, or a list of them for multi.
    void answer(const QString &question, const QVariant &value);

    // Reads a description in the player's own words ("turning is twitchy
    // halfway through the push") and returns the answers it implies for this
    // stage, question id to option id(s), plus "understood": a list of
    // plain-words labels of what was recognised. It only proposes answers;
    // the player sees them picked and can change them before submitting.
    QVariantMap understand(const QString &text) const;
    // Keeps only answers that name a real question and option of this
    // stage, so a proposal from anywhere (the phrase matcher or a local
    // model) can be applied safely.
    QVariantMap validAnswers(const QVariantMap &proposal) const;
    // Applies a validated proposal on top of the answers so far.
    void applyAnswers(const QVariantMap &proposal);
    // Every question this stage could ask, as if every area were picked,
    // for describing the choices to a local model.
    QVariantList allQuestions() const;
    // The options' labels for a set of answers, in question order.
    QStringList labels(const QVariantMap &answers) const;

    // The body of an Ollama /api/generate request that asks a local model to
    // turn the player's words into this stage's answers, and the answers
    // read back from the model's reply text. The model must consider every
    // question (each allows "unknown"), and only option ids are kept.
    QJsonObject ollamaRequest(const QString &text, const QString &model) const;
    static QVariantMap readOllama(const QString &reply);
    QVariantMap answers() const { return m_answers; }
    // Every question that applies has an answer.
    bool complete() const;

    // Turns the answers into changes for the trial profile and tips for the
    // game, from Intake or FollowUp to Ready, or to Done when everything
    // feels right. `game` holds the in-game settings as the player last
    // typed them into deadzone.
    void submit(const Profile &profile, const QHash<QString, double> &game, const Measured &measured);
    QList<Change> changes() const { return m_changes; }
    QList<Tip> tips() const { return m_tips; }
    void confirmTip(const QString &key);
    // The last follow-up said the trial felt worse than the normal profile:
    // the backend puts the profile back as it was before the last round's
    // changes, then applies the new, smaller ones.
    bool revert() const { return m_revert; }

    // Ready to Playing, and Playing to FollowUp.
    void beginRound(int minutes, qint64 nowSecs);
    void endRound();
    int minutes() const { return m_minutes; }
    qint64 roundEnds() const { return m_roundEnds; }

    // The profile the tune started from and the trial copy, by name.
    QString baseName() const { return m_base; }
    QString trialName() const { return m_trial; }
    void setProfiles(const QString &base, const QString &trial) { m_base = base; m_trial = trial; }
    // The trial as it was before the last changes, for revert().
    QJsonObject before() const { return m_before; }
    void setBefore(const QJsonObject &profile) { m_before = profile; }

    // The areas still being tuned: steering, aerial, small, flips, creep, boost.
    QStringList active() const { return m_active; }
    // How big the next nudge in an area is, 1 at first, halving on a reversal.
    double scale(const QString &area) const { return m_scale.value(area, 1.0); }

    // Everything the window shows, labels and formatted values included.
    QVariantMap state() const;

    QJsonObject toJson() const;
    static Coach fromJson(const QJsonObject &object);

    // How a key is named and its value written, for the window and tests.
    static QString label(const QString &key);
    static QString format(const QString &key, double value);

private:
    // Moves an area one step in a direction (+1 or -1), halving its step when
    // that reverses the area's last direction. Returns the step to use.
    double step(const QString &area, int direction);
    void change(const QString &key, double from, double to, const QString &why);
    void tip(const QString &key, double from, double to, const QString &why);

    Stage m_stage = Idle;
    int m_round = 0;
    QVariantMap m_answers;
    QStringList m_active;
    QString m_where;   // Where on the stick steering or small moves feel wrong.
    QHash<QString, double> m_scale;
    QHash<QString, int> m_direction;
    QList<Change> m_changes;
    QList<Tip> m_tips;
    bool m_revert = false;
    QString m_mode = "feel";
    QVariantList m_measured;      // {text, why, settings, picked}
    bool m_trialChanged = false;  // The trial differs from the normal profile.
    bool m_touched = false;   // The area being worked out changed something.
    int m_minutes = 10;
    qint64 m_roundEnds = 0;
    QString m_base, m_trial;
    QJsonObject m_before;
    QVariantList m_history;   // Per round: {round, overall, summary}.
};
