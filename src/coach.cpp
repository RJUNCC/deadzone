#include "coach.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Coach", text);
}

// The size of a full step in each kind of setting. An area's scale (1, then
// halving on each reversal) multiplies it.
constexpr double curveStep = 0.3, antiStep = 0.03, outerStep = 0.05, innerStep = 0.03, triggerStep = 0.05;
constexpr double sensitivityStep = 0.2, dodgeStep = 0.1;
// Nudges never shrink past a quarter of the first: below that a change is
// hard to feel in a few matches.
constexpr double smallestScale = 0.25;

double round2(double v)
{
    return std::round(v * 100) / 100;
}

QVariantMap option(const QString &id, const QString &label)
{
    return {{"id", id}, {"label", label}};
}

QVariantMap question(const QString &id, const QString &text, const QVariantList &options, bool multi = false)
{
    return {{"id", id}, {"text", text}, {"options", options}, {"multi", multi}};
}

const QStringList allAreas{"steering", "aerial", "small", "flips", "creep", "boost"};

QString areaLabel(const QString &area)
{
    if (area == "steering") return tr("Steering on the ground");
    if (area == "aerial") return tr("Control in the air");
    if (area == "small") return tr("Small corrections");
    if (area == "flips") return tr("Flips and double jumps");
    if (area == "creep") return tr("The car moves on its own");
    if (area == "boost") return tr("Boost doesn't reach full");
    return area;
}

QVariantList areaOptions(const QStringList &areas)
{
    QVariantList options;
    for (const QString &area : areas)
        options.append(option(area, areaLabel(area)));
    return options;
}

QStringList listOf(const QVariant &value)
{
    return value.typeId() == QMetaType::QString ? QStringList{value.toString()} : value.toStringList();
}

const char *stageNames[] = {"idle", "intake", "ready", "playing", "followup", "done"};

}

QString Coach::label(const QString &key)
{
    if (key == "left.curve") return tr("Response curve");
    if (key == "left.anti") return tr("Anti-deadzone");
    if (key == "left.outer") return tr("Outer edge");
    if (key == "left.inner") return tr("Deadzone");
    if (key == "left.custom") return tr("Drawn curve");
    if (key == "r2.outer") return tr("Right trigger outer edge");
    if (key == "steering") return tr("Steering Sensitivity");
    if (key == "aerial") return tr("Aerial Sensitivity");
    if (key == "deadzone") return tr("Controller Deadzone");
    if (key == "dodge") return tr("Dodge Deadzone");
    return key;
}

QString Coach::format(const QString &key, double value)
{
    if (key.endsWith(".custom"))
        return value >= 0.5 ? tr("On") : tr("Off");
    if (key.endsWith(".inner") || key.endsWith(".anti") || key.endsWith(".outer"))
        return QString("%1%").arg(std::lround(value * 100));
    return QString::number(value, 'f', 2);
}

void Coach::startMeasure()
{
    *this = Coach();
    m_mode = "measure";
    m_stage = Ready;
}

void Coach::setMeasured(const QVariantList &suggestions)
{
    m_measured.clear();
    for (const QVariant &s : suggestions) {
        QVariantMap item = s.toMap();
        item.insert("picked", false);
        m_measured.append(item);
    }
}

void Coach::pickMeasured(int index, bool picked)
{
    if (index < 0 || index >= m_measured.size())
        return;
    QVariantMap item = m_measured.at(index).toMap();
    item.insert("picked", picked);
    m_measured[index] = item;
}

void Coach::start()
{
    *this = Coach();
    m_stage = Intake;
}

void Coach::cancel()
{
    *this = Coach();
}

QVariantList Coach::questions() const
{
    QVariantList list;
    const auto chosen = [&](const QString &id) { return listOf(m_answers.value(id)); };
    if (m_stage == Intake) {
        list.append(question("areas", tr("What feels off? Pick everything that applies."), areaOptions(allAreas), true));
        const QStringList areas = chosen("areas");
        if (areas.contains("steering"))
            list.append(question("steering", tr("How does steering feel?"),
                                 {option("twitchy", tr("Too twitchy")), option("slow", tr("Too slow")),
                                  option("uneven", tr("Speeds up unevenly"))}));
        if (areas.contains("steering") || areas.contains("small"))
            list.append(question("where", tr("Where on the stick does it feel wrong?"),
                                 {option("start", tr("Right as I start pushing")), option("middle", tr("Mid-push")),
                                  option("edge", tr("Near the edge")), option("all", tr("All over"))}));
        if (areas.contains("aerial"))
            list.append(question("aerial", tr("How does air control feel?"),
                                 {option("twitchy", tr("Overshoots, hard to stop")), option("slow", tr("Too slow to turn"))}));
        if (areas.contains("flips"))
            list.append(question("flips", tr("What goes wrong with flips?"),
                                 {option("accidental", tr("I flip when I only meant to double jump")),
                                  option("doublejump", tr("I double jump when I meant to flip"))}));
        return list;
    }
    if (m_stage != FollowUp)
        return list;

    // Only once the trial differs from the normal profile is there anything to compare.
    if (m_trialChanged)
        list.append(question("overall", tr("Compared with your normal profile, the trial feels…"),
                             {option("better", tr("Better")), option("same", tr("About the same")), option("worse", tr("Worse"))}));
    const QVariantMap good = option("good", tr("Good now"));
    const QStringList added = chosen("more");
    const auto asks = [&](const QString &area) { return m_active.contains(area) || added.contains(area); };
    if (asks("steering"))
        list.append(question("steering", tr("Steering now:"),
                             {option("twitchy", tr("Too twitchy")), option("slow", tr("Too slow")),
                              option("uneven", tr("Speeds up unevenly")), good}));
    if ((added.contains("steering") || added.contains("small")) && m_where.isEmpty())
        list.append(question("where", tr("Where on the stick does it feel wrong?"),
                             {option("start", tr("Right as I start pushing")), option("middle", tr("Mid-push")),
                              option("edge", tr("Near the edge")), option("all", tr("All over"))}));
    if (asks("aerial"))
        list.append(question("aerial", tr("Air control now:"),
                             {option("twitchy", tr("Overshoots, hard to stop")), option("slow", tr("Too slow to turn")), good}));
    if (asks("small"))
        list.append(question("small", tr("Small corrections now:"),
                             {option("ignored", tr("Still get ignored")), option("touchy", tr("Now too touchy")), good}));
    if (asks("flips"))
        list.append(question("flips", tr("Flips now:"),
                             {option("accidental", tr("Flip when I meant to double jump")),
                              option("doublejump", tr("Double jump when I meant to flip")), good}));
    if (asks("creep"))
        list.append(question("creep", tr("Does the car still move on its own?"),
                             {option("still", tr("Yes, still")), good}));
    if (asks("boost"))
        list.append(question("boost", tr("Does boost reach full now?"),
                             {option("still", tr("No, still not")), good}));

    QStringList others;
    for (const QString &area : allAreas)
        if (!m_active.contains(area))
            others.append(area);
    QVariantList moreOptions = areaOptions(others);
    moreOptions.prepend(option("none", tr("Nothing else")));
    list.append(question("more", tr("Anything else feel off now?"), moreOptions, true));
    return list;
}

void Coach::answer(const QString &question, const QVariant &value)
{
    if (m_stage != Intake && m_stage != FollowUp)
        return;
    QVariant stored = value;
    if (question == "more") {
        // "Nothing else" and an area cannot both be picked: whichever was
        // picked last wins.
        QStringList picked = listOf(value);
        if (picked.size() > 1 && picked.contains("none")) {
            if (picked.last() == "none")
                picked = {"none"};
            else
                picked.removeAll("none");
        }
        stored = picked;
    }
    m_answers.insert(question, stored);
}

namespace {

// A phrase counts when it starts a word ("air" is not in "repair") and no
// negation sits just before it in the same clause: "not twitchy", "isn't
// slow", "no longer drifts". Phrases are stems, so "rotat" finds "rotation";
// one that must be a whole word carries its own spaces (" dead ").
bool mentions(const QString &clause, const QStringList &phrases)
{
    // Typed fast, "don't" is often "dont".
    static const QStringList negations{"not ", "n't ", "no longer ", "never ", "no ", "dont ", "doesnt ", "didnt ",
                                       "isnt ", "cant ", "wont ", "arent "};
    for (const QString &phrase : phrases) {
        for (qsizetype at = clause.indexOf(phrase); at >= 0; at = clause.indexOf(phrase, at + 1)) {
            if (at > 0 && phrase.front().isLetter() && clause.at(at - 1).isLetterOrNumber())
                continue;
            const QString before = clause.mid(std::max<qsizetype>(0, at - 12), std::min<qsizetype>(at, 12));
            const bool negated = std::any_of(negations.cbegin(), negations.cend(),
                                             [&](const QString &n) { return before.endsWith(n) || before.contains(" " + n); });
            if (!negated)
                return true;
        }
    }
    return false;
}

const QStringList airWords{"air", "aerial", "rotat", "pitch", "yaw", "roll", "360", "spin"};
const QStringList steeringWords{"steer", "turn", "ground", "driving", "drive", "corner"};
const QStringList smallWords{"small", "tiny", "little adjust", "fine adjust", "micro", "slight", "precise", "precision", "correction"};
const QStringList ignoredWords{"ignored", "nothing happens", "doesn't register", "dont register", "don't register", "not register",
                               " dead ", "no response", "doesn't respond", "unresponsive"};
const QStringList creepWords{"drift", "on its own", "by itself", "creep", "pulls", "pulling", "moves without", "ghost",
                             "deadzone is too small", "deadzone too small", "bigger deadzone", "more deadzone"};
const QStringList boostWords{"boost", "trigger", "r2"};
const QStringList fullWords{"full", "all the way", "reach", "bottom", "max"};
const QStringList flipWords{"flip", "dodge", "double jump"};
const QStringList twitchyWords{"twitch", "jitter", "too sensitive", "oversensitive", "overshoot", "too fast", "too quick",
                               "too much", "jerky", "snappy", "touchy", "hard to control", "hard to stop", "floaty",
                               "over rotat", "overrotat", "over-rotat", "over air roll", "over-air roll", "over airroll",
                               "over rolling", "over roll", "over spin", "overturn", "over turn", "over-turn", "oversteer",
                               "over steer", "spins too", "rolls too"};
const QStringList slowWords{"slow", "sluggish", "heavy", "lazy", "too little", "not enough", "have to push", "push far",
                            "takes forever", "laggy", "delayed", "more responsive", "want it fast", "want it faster",
                            "wish it was fast", "wish it were fast", "bit faster", "little faster", "faster with",
                            "not responsive", "not fast enough", "speed it up"};
const QStringList unevenWords{"speeds up", "sudden", "jumps", "accelerat", "uneven", "weird", "inconsistent", "spike", "out of nowhere",
                              "gets faster", "gest faster", "goes faster", "only faster", "faster at the end", "faster near the end"};
const QStringList goodWords{"good now", "fine now", "feels good", "feels great", "perfect", "better now", "fixed", "solved", "good", "great"};

}

QVariantMap Coach::understand(const QString &text) const
{
    QVariantMap out;
    if (m_stage != Intake && m_stage != FollowUp)
        return out;
    const QString lower = " " + text.toLower().simplified() + " ";
    // Clauses: each one is usually about one thing.
    static const QRegularExpression split(R"([.;!?,\n]| but | and | also | while | though )");
    QStringList clauses = lower.split(split, Qt::SkipEmptyParts);
    for (QString &c : clauses)
        c = " " + c.trimmed() + " ";

    QStringList areas;
    auto addArea = [&](const QString &area) {
        if (!areas.contains(area))
            areas.append(area);
    };
    const bool airOnly = mentions(lower, airWords) && !mentions(lower, steeringWords);

    for (const QString &c : std::as_const(clauses)) {
        const bool air = mentions(c, airWords);
        // "Turn" in a clause about the air is turning in the air; only
        // ground words make it about steering then.
        const bool steer = air ? mentions(c, {"ground", "steer", "driving", "drive", "corner"}) : mentions(c, steeringWords);
        const bool small = mentions(c, smallWords);
        const bool twitchy = mentions(c, twitchyWords), slow = mentions(c, slowWords), uneven = mentions(c, unevenWords);
        const bool good = m_stage == FollowUp && mentions(c, goodWords) && !twitchy && !slow && !uneven;

        if (mentions(c, creepWords)) {
            addArea("creep");
            if (m_stage == FollowUp)
                out.insert("creep", good ? "good" : "still");
        }
        if (mentions(c, boostWords) && (mentions(c, fullWords) || good)) {
            addArea("boost");
            if (m_stage == FollowUp)
                out.insert("boost", good ? "good" : "still");
        }
        if (mentions(c, flipWords)) {
            const bool wantedFlip = mentions(c, {"instead of flip", "won't flip", "wont flip", "doesn't flip", "doesnt flip",
                                                 "no flip", "double jump instead", "meant to flip", "want to flip"});
            const bool accidental = mentions(c, {"accident", "unintended", "instead of double jump", "meant to double jump",
                                                 "random flip", "flip when i", "flips when i", "flipping when"});
            // "I don't accidentally flip": the problem is named only to deny it.
            const bool denied = !accidental && c.contains("accident");
            if (good || denied) {
                if (m_stage == FollowUp)
                    out.insert("flips", "good");
            } else if (wantedFlip) {
                addArea("flips");
                out.insert("flips", "doublejump");
            } else if (accidental) {
                addArea("flips");
                out.insert("flips", "accidental");
            }
        }
        if (small && (mentions(c, ignoredWords) || slow)) {
            addArea("small");
            if (m_stage == FollowUp)
                out.insert("small", "ignored");
        } else if (small && twitchy && m_stage == FollowUp) {
            addArea("small");
            out.insert("small", "touchy");
        } else if (small && good) {
            out.insert("small", "good");
        }

        // How it feels goes to what the clause is about: the air, the
        // ground, or (said on its own) whichever the text talks about.
        // "Only gets faster at the end" is uneven, even though it says faster.
        const QString feel = uneven && !twitchy ? "uneven" : twitchy ? "twitchy" : slow ? "slow" : good ? "good" : QString();
        if (feel.isEmpty() || (small && !steer && !air))
            continue;
        // An area's first stated feel wins: people lead with what bothers
        // them most, and later clauses tend to qualify it.
        const bool toAir = air || (!steer && airOnly);
        if (toAir) {
            addArea("aerial");
            if (feel != "uneven" && !out.contains("aerial"))
                out.insert("aerial", feel);
        }
        if (steer || !toAir) {
            addArea("steering");
            if (!out.contains("steering"))
                out.insert("steering", feel);
        }
    }

    // Where on the stick, anywhere in the text.
    if (mentions(lower, {"start push", "start to push", "starting to push", "first bit", "beginning", "begin", "slight push",
                         "barely push", "little push", "right away", "as soon as"}))
        out.insert("where", "start");
    else if (mentions(lower, {"halfway", "half way", "middle", "mid ", "mid-", "midway"}))
        out.insert("where", "middle");
    else if (mentions(lower, {"edge", "end of", "all the way", "full lock", "full turn", "near the end", "max", "outer"}))
        out.insert("where", "edge");
    else if (mentions(lower, {"everywhere", "all over", "whole stick", "entire"}))
        out.insert("where", "all");

    if (m_stage == Intake) {
        if (!areas.isEmpty())
            out.insert("areas", areas);
    } else {
        if (mentions(lower, {"better", "improv"}))
            out.insert("overall", "better");
        else if (mentions(lower, {"worse", "wors"}))
            out.insert("overall", "worse");
        else if (mentions(lower, {"same", "no difference", "can't tell", "cant tell"}))
            out.insert("overall", "same");
        QStringList more;
        for (const QString &area : std::as_const(areas))
            if (!m_active.contains(area))
                more.append(area);
        if (!more.isEmpty())
            out.insert("more", more);
    }

    QVariantMap result = validAnswers(out);
    result.insert("understood", labels(result));
    return result;
}

QVariantList Coach::allQuestions() const
{
    Coach scratch = *this;
    if (m_stage == Intake)
        scratch.answer("areas", allAreas);
    else if (m_stage == FollowUp)
        scratch.answer("more", allAreas);
    scratch.m_where.clear();
    return scratch.questions();
}

QJsonObject Coach::ollamaRequest(const QString &text, const QString &model) const
{
    QJsonObject properties;
    QJsonArray required;
    QString choices;
    for (const QVariant &q : allQuestions()) {
        const QVariantMap question = q.toMap();
        const QString id = question.value("id").toString();
        QJsonArray ids;
        QStringList listed;
        for (const QVariant &o : question.value("options").toList()) {
            ids.append(o.toMap().value("id").toString());
            listed.append(QString("%1 (%2)").arg(o.toMap().value("id").toString(), o.toMap().value("label").toString()));
        }
        if (question.value("multi").toBool()) {
            properties.insert(id, QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}, {"enum", ids}}}});
            listed.append("an empty list when none apply");
        } else {
            ids.append("unknown");
            properties.insert(id, QJsonObject{{"type", "string"}, {"enum", ids}});
            listed.append("unknown (the text does not say)");
        }
        required.append(id);
        choices += QString("- %1: %2 Options: %3\n").arg(id, question.value("text").toString(), listed.join(", "));
    }

    const bool followUp = m_stage == FollowUp;
    QString prompt =
        "You read how a Rocket League player says their controller feels, and answer multiple-choice questions for a "
        "tool that tunes their stick settings. Players write casually and with typos; read for meaning.\n\n"
        "Rules:\n"
        "- Answer every question. Use \"unknown\" (or an empty list) when the text says nothing about it.\n"
        "- Use only the option ids listed.\n"
        "- Air rolling, rotating, or turning and controlling the car in the air is air control (the aerial question), "
        "not steering. Turning or steering on the ground is steering.\n"
        "- Slow, sluggish, heavy, not responsive enough, or wanting it faster or more responsive means slow. "
        "Twitchy, too fast, overshooting, or hard to stop means twitchy. Getting faster suddenly, speeding up near the "
        "end of a turn, or jumping means uneven.\n"
        "- With mixed feelings, pick the way the player wants it to move: \"I like the slowness but wish it were a "
        "little more responsive\" is slow.\n"
        "- A problem the player says they do NOT have (\"I don't accidentally flip\") is not a problem: answer good "
        "if that question has good, otherwise leave it out.\n"
        "- Where on the stick: as soon as they start pushing is start; halfway is middle; at the end of the turn, all "
        "the way, or a full turn is edge.\n";
    if (followUp)
        prompt += "- overall compares the trial settings with their normal ones; unknown if they do not compare. "
                  "more lists areas that newly feel off, empty when nothing new.\n";
    prompt += "\nQuestions:\n" + choices
              + "\nExample: \"steering feels a bit slow halfway through, but flips are fine\" gives steering: slow, "
                "where: middle, flips: good (in a follow-up) and unknown for the rest.\n\n"
                "What the player wrote:\n" + text.left(2000);

    return {{"model", model}, {"prompt", prompt}, {"stream", false}, {"think", false},
            // Unload right away, so the model never sits in video memory while a game runs.
            {"keep_alive", 0}, {"options", QJsonObject{{"temperature", 0}}},
            {"format", QJsonObject{{"type", "object"}, {"properties", properties}, {"required", required}}}};
}

QVariantMap Coach::readOllama(const QString &reply)
{
    QVariantMap answers;
    const QJsonObject object = QJsonDocument::fromJson(reply.toUtf8()).object();
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (it.value().isString() && it.value().toString() != "unknown")
            answers.insert(it.key(), it.value().toString());
        else if (it.value().isArray() && !it.value().toArray().isEmpty())
            answers.insert(it.key(), it.value().toVariant().toStringList());
    }
    return answers;
}

QStringList Coach::labels(const QVariantMap &answers) const
{
    QStringList out;
    for (const QVariant &q : allQuestions()) {
        const QVariantMap question = q.toMap();
        const QStringList picked = listOf(answers.value(question.value("id").toString()));
        for (const QVariant &o : question.value("options").toList())
            if (picked.contains(o.toMap().value("id").toString()))
                out.append(o.toMap().value("label").toString());
    }
    return out;
}

QVariantMap Coach::validAnswers(const QVariantMap &proposal) const
{
    // Questions appear as answers unlock them, so apply in rounds on a copy
    // until nothing more is accepted.
    Coach scratch = *this;
    QVariantMap accepted;
    for (int pass = 0; pass < 4; ++pass) {
        bool added = false;
        for (const QVariant &q : scratch.questions()) {
            const QVariantMap question = q.toMap();
            const QString id = question.value("id").toString();
            if (accepted.contains(id) || !proposal.contains(id))
                continue;
            QStringList allowed;
            for (const QVariant &o : question.value("options").toList())
                allowed.append(o.toMap().value("id").toString());
            QStringList picked = listOf(proposal.value(id));
            picked.erase(std::remove_if(picked.begin(), picked.end(), [&](const QString &p) { return !allowed.contains(p); }),
                         picked.end());
            if (picked.isEmpty())
                continue;
            const QVariant value = question.value("multi").toBool() ? QVariant(picked) : QVariant(picked.first());
            accepted.insert(id, value);
            scratch.answer(id, value);
            added = true;
        }
        if (!added)
            break;
    }
    return accepted;
}

void Coach::applyAnswers(const QVariantMap &proposal)
{
    const QVariantMap valid = validAnswers(proposal);
    for (auto it = valid.cbegin(); it != valid.cend(); ++it)
        answer(it.key(), it.value());
}

bool Coach::complete() const
{
    const QVariantList list = questions();
    if (list.isEmpty())
        return false;
    for (const QVariant &q : list) {
        const QVariant a = m_answers.value(q.toMap().value("id").toString());
        if (listOf(a).isEmpty())
            return false;
    }
    return true;
}

double Coach::step(const QString &area, int direction)
{
    double &s = m_scale[area];
    if (s <= 0)
        s = 1.0;
    const int last = m_direction.value(area, 0);
    if (direction != 0 && last == -direction)
        s = std::max(smallestScale, s / 2);
    if (direction != 0)
        m_direction.insert(area, direction);
    return s;
}

void Coach::change(const QString &key, double from, double to, const QString &why)
{
    to = round2(to);
    if (std::abs(to - from) < 0.005)
        return;
    m_touched = true;
    // A later change to the same key replaces an earlier one this round.
    for (Change &c : m_changes)
        if (c.key == key) {
            c.to = to;
            c.why = why;
            return;
        }
    m_changes.append({key, from, to, why});
}

void Coach::tip(const QString &key, double from, double to, const QString &why)
{
    to = round2(to);
    if (std::abs(to - from) < 0.005)
        return;
    m_touched = true;
    m_tips.append({key, from, to, why, false});
}

void Coach::submit(const Profile &original, const QHash<QString, double> &game, const Measured &measured)
{
    if (!complete())
        return;
    const bool followUp = m_stage == FollowUp;
    m_changes.clear();
    m_tips.clear();
    m_revert = followUp && m_answers.value("overall").toString() == "worse";

    // Changes are worked out from the profile they will be applied to: the
    // trial as it was before the last round when that round felt worse.
    Profile profile = original;
    if (m_revert && !m_before.isEmpty()) {
        profile = Profile::fromJson(m_before);
        for (const QString &area : std::as_const(m_active))
            m_scale[area] = std::max(smallestScale, scale(area) / 2);
    }

    // Which areas this round is about, and what each says.
    QHash<QString, QString> says;
    if (!followUp) {
        m_active = listOf(m_answers.value("areas"));
        for (const QString &area : std::as_const(m_active))
            says.insert(area, area == "small" ? "ignored" : area == "creep" || area == "boost" ? "still"
                                                                                                 : m_answers.value(area).toString());
    } else {
        QStringList added = listOf(m_answers.value("more"));
        added.removeAll("none");
        QStringList next;
        for (const QString &area : allAreas) {
            if (!m_active.contains(area) && !added.contains(area))
                continue;
            const QString answer = m_answers.value(area).toString();
            if (answer == "good")
                continue;
            says.insert(area, answer);
            next.append(area);
        }
        m_active = next;
    }
    if (m_answers.contains("where"))
        m_where = m_answers.value("where").toString();

    const StickSettings &stick = profile.left;
    // An area with nothing left to nudge leaves the tune, so a round never
    // repeats with no change at all.
    auto settle = [&](const QString &area) {
        if (says.contains(area) && !m_touched)
            m_active.removeAll(area);
    };
    const double steering = game.value("steering", 1.0), aerial = game.value("aerial", 1.0);

    m_touched = false;
    if (says.contains("steering")) {
        const QString feel = says.value("steering");
        const int dir = feel == "slow" ? 1 : feel == "twitchy" ? -1 : 0;
        const double s = step("steering", dir);
        const bool drawn = stick.custom;
        double curve = drawn ? 1.0 : stick.curve;
        if (drawn)
            change("left.custom", 1, 0, tr("Back to the plain curve, so it can be nudged a step at a time."));
        if (feel == "uneven") {
            if (m_where == "edge") {
                change("left.outer", stick.outer, std::min(1.0, stick.outer + outerStep * s),
                       tr("Full turn arrives a little later, so the last part of the push stops jumping."));
            } else if (std::abs(curve - 1.0) > 0.005) {
                const double toward = curve > 1 ? std::max(1.0, curve - curveStep * s) : std::min(1.0, curve + curveStep * s);
                change("left.curve", curve, toward, tr("A straighter curve speeds up evenly from start to end."));
            } else if (stick.outer < 0.995) {
                // Already straight: the jump is full turn arriving early.
                change("left.outer", stick.outer, std::min(1.0, stick.outer + outerStep * s),
                       tr("The curve is already straight, so full turn arrives a little later instead."));
            } else if (stick.anti > 0) {
                change("left.anti", stick.anti, std::max(0.0, stick.anti - antiStep * s),
                       tr("The first bit of push no longer jumps ahead."));
            }
        } else if (m_where == "start" && (dir > 0 || stick.anti > 0)) {
            change("left.anti", stick.anti, std::clamp(stick.anti + dir * antiStep * s, 0.0, 0.3),
                   dir > 0 ? tr("The first bit of push turns a little more.") : tr("The first bit of push turns a little less."));
        } else if (m_where == "edge") {
            change("left.outer", stick.outer, std::clamp(stick.outer - dir * outerStep * s, 0.6, 1.0),
                   dir > 0 ? tr("Full turn arrives a little sooner.") : tr("Full turn arrives a little later."));
        } else {
            change("left.curve", curve, std::clamp(curve - dir * curveStep * s, 0.5, 3.0),
                   dir > 0 ? tr("Turns harder for the same push.") : tr("Calmer around the middle of the stick, for finer steering."));
        }
        if (dir < 0 && steering > 1.0)
            tip("steering", steering, std::max(1.0, steering - sensitivityStep * s),
                tr("Lower sensitivity in the game calms steering too."));
        else if (dir > 0 && steering < 2.0)
            tip("steering", steering, std::min(2.0, steering + sensitivityStep * s),
                tr("Higher sensitivity in the game reaches full turn sooner."));
    }

    settle("steering");
    m_touched = false;
    if (says.contains("aerial")) {
        const int dir = says.value("aerial") == "slow" ? 1 : -1;
        const double s = step("aerial", dir);
        // Air control is the same stick as steering, so the change goes to
        // the game's own air setting and leaves the ground alone.
        tip("aerial", aerial, std::clamp(aerial + dir * sensitivityStep * s, 1.0, 2.0),
            dir > 0 ? tr("The car rotates faster in the air.") : tr("The car rotates slower in the air, so it is easier to stop on target."));
    }

    settle("aerial");
    m_touched = false;
    if (says.contains("small")) {
        const int dir = says.value("small") == "touchy" ? -1 : 1;
        const double s = step("small", dir);
        // Never below what the stick drifts at rest, or the car creeps.
        const double floor = measured.leftDrift >= 0 ? Curves::ceilPercent(measured.leftDrift + 0.02) : 0.02;
        if (dir > 0) {
            if (stick.inner - innerStep * s >= floor)
                change("left.inner", stick.inner, stick.inner - innerStep * s, tr("A smaller deadzone lets small moves through."));
            else
                change("left.anti", stick.anti, std::min(0.3, stick.anti + antiStep * s),
                       tr("The deadzone is already as small as your stick's drift allows, so small moves start a little stronger instead."));
            if (game.value("deadzone", 0) > 0.02)
                tip("deadzone", game.value("deadzone", 0), 0,
                    tr("The game's own deadzone stacks on top of deadzone's. Set it to 0 and let deadzone handle it."));
        } else if (stick.anti > 0) {
            change("left.anti", stick.anti, std::max(0.0, stick.anti - antiStep * s), tr("Small moves start a little softer."));
        } else {
            change("left.inner", stick.inner, std::min(Curves::maxDeadzone, stick.inner + innerStep * s),
                   tr("A slightly bigger deadzone, so a light touch does nothing."));
        }
    }

    settle("small");
    m_touched = false;
    if (says.contains("creep")) {
        const double s = step("creep", 1);
        double target = stick.inner + innerStep * s;
        if (measured.leftDrift >= 0)
            target = std::max(stick.inner + 0.01, Curves::ceilPercent(measured.leftDrift + 0.02));
        change("left.inner", stick.inner, std::min(Curves::maxDeadzone, target),
               measured.leftDrift >= 0 ? tr("Your stick rests at %1%, so the deadzone goes just past it.").arg(std::lround(measured.leftDrift * 100))
                                       : tr("A bigger deadzone, so a resting stick does nothing."));
    }

    settle("creep");
    m_touched = false;
    if (says.contains("flips")) {
        const int dir = says.value("flips") == "accidental" ? 1 : -1;
        const double s = step("flips", dir);
        const double dodge = game.value("dodge", 0.5);
        tip("dodge", dodge, std::clamp(dodge + dir * dodgeStep * s, 0.1, 0.9),
            dir > 0 ? tr("A higher Dodge Deadzone needs a bigger push to flip, so a second jump stays a double jump.")
                    : tr("A lower Dodge Deadzone flips with a smaller push."));
    }

    settle("flips");
    m_touched = false;
    if (says.contains("boost")) {
        const double s = step("boost", 1);
        change("r2.outer", profile.r2.outer, std::max(0.5, profile.r2.outer - triggerStep * s),
               tr("Full boost arrives before the trigger bottoms out."));
    }

    settle("boost");

    m_history.append(QVariantMap{{"round", m_round}, {"overall", followUp ? m_answers.value("overall") : QVariant("start")},
                                 {"changes", int(m_changes.size())}, {"tips", int(m_tips.size())}});
    m_answers.clear();
    // What was measured and ticked joins the round's changes. A measured
    // value wins over a feel nudge to the same setting: it comes from the
    // stick itself.
    for (const QVariant &m : std::as_const(m_measured)) {
        const QVariantMap item = m.toMap();
        if (!item.value("picked").toBool())
            continue;
        const QVariantMap settings = item.value("settings").toMap();
        for (auto it = settings.cbegin(); it != settings.cend(); ++it)
            change(it.key(), profile.value(it.key()), it.value().toDouble(), item.value("text").toString());
    }
    m_measured.clear();
    // Game settings to type in count too: the setup then differs.
    if (!m_changes.isEmpty() || !m_tips.isEmpty())
        m_trialChanged = true;
    m_stage = m_active.isEmpty() && m_changes.isEmpty() && m_tips.isEmpty() ? Done : Ready;
}

void Coach::confirmTip(const QString &key)
{
    for (Tip &t : m_tips)
        if (t.key == key)
            t.done = true;
}

void Coach::beginRound(int minutes, qint64 nowSecs)
{
    if (m_stage != Ready)
        return;
    m_minutes = std::clamp(minutes, 1, 30);
    m_roundEnds = nowSecs + m_minutes * 60;
    ++m_round;
    m_stage = Playing;
}

void Coach::endRound()
{
    if (m_stage != Playing)
        return;
    m_roundEnds = 0;
    m_answers.clear();
    m_stage = FollowUp;
}

QVariantMap Coach::state() const
{
    QVariantList changes, tips, active;
    for (const Change &c : m_changes)
        changes.append(QVariantMap{{"key", c.key}, {"label", label(c.key)}, {"from", format(c.key, c.from)},
                                   {"to", format(c.key, c.to)}, {"why", c.why}});
    for (const Tip &t : m_tips)
        tips.append(QVariantMap{{"key", t.key}, {"label", label(t.key)}, {"from", format(t.key, t.from)},
                                {"to", format(t.key, t.to)}, {"value", t.to}, {"why", t.why}, {"done", t.done}});
    for (const QString &area : m_active)
        active.append(areaLabel(area));
    return {{"stage", QString::fromLatin1(stageNames[m_stage])}, {"round", m_round}, {"questions", questions()},
            {"answers", m_answers}, {"complete", complete()}, {"changes", changes}, {"tips", tips},
            {"active", active}, {"minutes", m_minutes}, {"roundEnds", m_roundEnds}, {"reverted", m_revert},
            {"base", m_base}, {"trial", m_trial}, {"history", m_history}, {"mode", m_mode},
            {"measured", m_measured}, {"trialChanged", m_trialChanged}};
}

QJsonObject Coach::toJson() const
{
    QJsonArray changes, tips;
    for (const Change &c : m_changes)
        changes.append(QJsonObject{{"key", c.key}, {"from", c.from}, {"to", c.to}, {"why", c.why}});
    for (const Tip &t : m_tips)
        tips.append(QJsonObject{{"key", t.key}, {"from", t.from}, {"to", t.to}, {"why", t.why}, {"done", t.done}});
    QJsonObject scales, directions;
    for (auto it = m_scale.cbegin(); it != m_scale.cend(); ++it)
        scales.insert(it.key(), it.value());
    for (auto it = m_direction.cbegin(); it != m_direction.cend(); ++it)
        directions.insert(it.key(), it.value());
    return {{"stage", QString::fromLatin1(stageNames[m_stage])}, {"round", m_round},
            {"answers", QJsonObject::fromVariantMap(m_answers)}, {"active", QJsonArray::fromStringList(m_active)},
            {"where", m_where}, {"scales", scales}, {"directions", directions}, {"changes", changes}, {"tips", tips},
            {"revert", m_revert}, {"minutes", m_minutes}, {"roundEnds", m_roundEnds}, {"base", m_base},
            {"trial", m_trial}, {"before", m_before}, {"history", QJsonArray::fromVariantList(m_history)},
            {"mode", m_mode}, {"measured", QJsonArray::fromVariantList(m_measured)}, {"trialChanged", m_trialChanged}};
}

Coach Coach::fromJson(const QJsonObject &o)
{
    Coach c;
    const QString stage = o.value("stage").toString();
    for (int i = 0; i < int(std::size(stageNames)); ++i)
        if (stage == QLatin1String(stageNames[i]))
            c.m_stage = Stage(i);
    c.m_round = o.value("round").toInt();
    c.m_answers = o.value("answers").toObject().toVariantMap();
    for (const QJsonValue &v : o.value("active").toArray())
        if (allAreas.contains(v.toString()))
            c.m_active.append(v.toString());
    c.m_where = o.value("where").toString();
    const QJsonObject scales = o.value("scales").toObject(), directions = o.value("directions").toObject();
    for (auto it = scales.begin(); it != scales.end(); ++it)
        c.m_scale.insert(it.key(), std::clamp(it.value().toDouble(1.0), smallestScale, 1.0));
    for (auto it = directions.begin(); it != directions.end(); ++it)
        c.m_direction.insert(it.key(), std::clamp(it.value().toInt(), -1, 1));
    for (const QJsonValue &v : o.value("changes").toArray()) {
        const QJsonObject x = v.toObject();
        c.m_changes.append({x.value("key").toString(), x.value("from").toDouble(), x.value("to").toDouble(), x.value("why").toString()});
    }
    for (const QJsonValue &v : o.value("tips").toArray()) {
        const QJsonObject x = v.toObject();
        c.m_tips.append({x.value("key").toString(), x.value("from").toDouble(), x.value("to").toDouble(),
                         x.value("why").toString(), x.value("done").toBool()});
    }
    c.m_revert = o.value("revert").toBool();
    c.m_minutes = std::clamp(o.value("minutes").toInt(10), 1, 30);
    c.m_roundEnds = qint64(o.value("roundEnds").toDouble());
    c.m_base = o.value("base").toString();
    c.m_trial = o.value("trial").toString();
    c.m_before = o.value("before").toObject();
    c.m_history = o.value("history").toArray().toVariantList();
    c.m_mode = o.value("mode").toString("feel") == "measure" ? "measure" : "feel";
    c.m_measured = o.value("measured").toArray().toVariantList();
    // Tunes saved before this field existed had changed their trial.
    c.m_trialChanged = o.value("trialChanged").toBool(c.m_round > 0 || !c.m_changes.isEmpty());
    return c;
}
