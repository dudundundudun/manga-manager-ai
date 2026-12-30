#include "core/tag_synonyms.hpp"

#include "core/parser.hpp"

#include <QRegularExpression>
#include <QSet>

namespace mma::core {

namespace {

bool containsCyrillic(const QString& s) {
    for (QChar c : s) {
        const char16_t u = c.unicode();
        if ((u >= 0x0400 && u <= 0x04FF)) {
            return true;
        }
    }
    return false;
}

QString stemRussianWord(const QString& word) {
    if (word.size() < 5 || !containsCyrillic(word)) {
        return word;
    }

    // 1. Common 3-letter Russian adjective / participle / plural oblique suffixes
    static const QStringList kSuffix3 = {
        QStringLiteral("ого"), QStringLiteral("его"), QStringLiteral("ому"), QStringLiteral("ему"),
        QStringLiteral("ыми"), QStringLiteral("ими"), QStringLiteral("ами"), QStringLiteral("ями"),
        QStringLiteral("иях"), QStringLiteral("иям"), QStringLiteral("ией"), QStringLiteral("ией"),
    };
    for (const QString& suf : kSuffix3) {
        if (word.size() >= suf.size() + 3 && word.endsWith(suf)) {
            return word.left(word.size() - suf.size());
        }
    }

    // 2. Common 2-letter Russian adjective / noun suffixes
    static const QStringList kSuffix2 = {
        QStringLiteral("ая"), QStringLiteral("яя"), QStringLiteral("ое"), QStringLiteral("ее"),
        QStringLiteral("ые"), QStringLiteral("ие"), QStringLiteral("ую"), QStringLiteral("юю"),
        QStringLiteral("ой"), QStringLiteral("ей"), QStringLiteral("ый"), QStringLiteral("ий"),
        QStringLiteral("ым"), QStringLiteral("им"), QStringLiteral("ых"), QStringLiteral("их"),
        QStringLiteral("ом"), QStringLiteral("ем"), QStringLiteral("ов"), QStringLiteral("ев"),
        QStringLiteral("ам"), QStringLiteral("ям"), QStringLiteral("ах"), QStringLiteral("ях"),
        QStringLiteral("ия"), QStringLiteral("ии"), QStringLiteral("ию"), QStringLiteral("ью"),
    };
    for (const QString& suf : kSuffix2) {
        if (word.size() >= suf.size() + 3 && word.endsWith(suf)) {
            return word.left(word.size() - suf.size());
        }
    }

    // 3. Single-letter noun endings for longer words (>= 5 chars)
    static const QStringList kSuffix1 = {
        QStringLiteral("а"), QStringLiteral("я"), QStringLiteral("ы"), QStringLiteral("и"),
        QStringLiteral("у"), QStringLiteral("ю"), QStringLiteral("е"), QStringLiteral("о"),
        QStringLiteral("ь"),
    };
    for (const QString& suf : kSuffix1) {
        if (word.size() >= 5 && word.endsWith(suf)) {
            return word.left(word.size() - 1);
        }
    }
    return word;
}

}  // namespace

QString normalizeSynonymKey(const QString& text) {
    QString s = casefold(norm(text));
    if (s.isEmpty()) {
        return {};
    }
    s.replace(QChar(0x0451), QChar(0x0435));  // ё -> е
    s.replace(QLatin1Char('_'), QLatin1Char(' '));
    s.replace(QLatin1Char('-'), QLatin1Char(' '));
    s.replace(QChar(0x2013), QLatin1Char(' '));
    s.replace(QChar(0x2014), QLatin1Char(' '));
    s.replace(QLatin1Char('/'), QLatin1Char(' '));
    static const QRegularExpression reMultiSpace(QStringLiteral(R"(\s+)"));
    s.replace(reMultiSpace, QStringLiteral(" "));
    return s.trimmed();
}

QString stemRussianPhrase(const QString& normalizedPhrase) {
    if (normalizedPhrase.isEmpty()) {
        return {};
    }
    const QStringList words = normalizedPhrase.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList stemmed;
    stemmed.reserve(words.size());
    for (const QString& w : words) {
        stemmed.append(stemRussianWord(w));
    }
    return stemmed.join(QLatin1Char(' '));
}

void TagSynonymDictionary::addConcept(const char* englishCsv, const char* russianCsv) {
    TagSynonymConcept c;
    const QStringList enRaw = QString::fromUtf8(englishCsv).split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& e : enRaw) {
        const QString clean = casefold(norm(e));
        if (!clean.isEmpty() && !c.englishForms.contains(clean)) {
            c.englishForms.append(clean);
        }
    }
    if (c.englishForms.isEmpty()) {
        return;
    }
    c.canonicalEnglish = c.englishForms.first();

    const QStringList ruRaw = QString::fromUtf8(russianCsv).split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& r : ruRaw) {
        const QString clean = norm(r);
        if (!clean.isEmpty() && !c.russianForms.contains(clean)) {
            c.russianForms.append(clean);
        }
    }
    if (c.russianForms.isEmpty()) {
        return;
    }
    concepts_.push_back(std::move(c));
}

void TagSynonymDictionary::buildIndexes() {
    exactRuIndex_.clear();
    stemRuIndex_.clear();
    exactEnIndex_.clear();

    auto appendUnique = [](std::vector<int>& vec, int idx) {
        if (std::find(vec.begin(), vec.end(), idx) == vec.end()) {
            vec.push_back(idx);
        }
    };

    for (int idx = 0; idx < static_cast<int>(concepts_.size()); ++idx) {
        const TagSynonymConcept& c = concepts_[static_cast<std::size_t>(idx)];
        for (const QString& en : c.englishForms) {
            appendUnique(exactEnIndex_[normalizeSynonymKey(en)], idx);
        }
        for (const QString& ru : c.russianForms) {
            const QString nk = normalizeSynonymKey(ru);
            if (!nk.isEmpty()) {
                appendUnique(exactRuIndex_[nk], idx);
                const QString sk = stemRussianPhrase(nk);
                if (!sk.isEmpty()) {
                    appendUnique(stemRuIndex_[sk], idx);
                }
            }
        }
    }
}

const TagSynonymDictionary& TagSynonymDictionary::builtin() {
    static const TagSynonymDictionary dict = []() {
        TagSynonymDictionary d;
        // ---------------------------------------------------------------------
        // 1. Visual Style, Color, Formats & Edition Quality (58 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("full color,color,colored,colorized", "цветная,полноцветная,полный цвет,в цвете,раскрашенная,цветной");
        d.addConcept("monochrome,black and white,grayscale,greyscale", "чб,ч/б,чёрно-белая,черно-белая,монохром,монохромная,серая");
        d.addConcept("partial color,mixed color", "частичный цвет,смешанная,цветные вставки,частично цветная");
        d.addConcept("sepia", "сепия,состаренная");
        d.addConcept("watercolor", "акварель,акварельная");
        d.addConcept("sketch,rough,draft", "набросок,скетч,черновик,эскиз");
        d.addConcept("lineart", "лайнарт,контурный рисунок,линейная графика");
        d.addConcept("pixel art", "пиксель-арт,пиксельная графика,пиксели");
        d.addConcept("3d,3dcg", "3д,трехмерная,трёхмерная,3д графика");
        d.addConcept("cg,cg set", "арты,подборка артов,цг,сборник артов");
        d.addConcept("artbook", "артбук,альбом иллюстраций,художественный альбом");
        d.addConcept("doujinshi", "додзинси,додзя,фанатская манга,самиздат");
        d.addConcept("tankobon", "танкобон,том,печатный том,книжное издание");
        d.addConcept("anthology", "антология,сборник рассказов,сборник авторов");
        d.addConcept("webtoon,long strip", "вебтун,длинная полоса,вертикальный комикс");
        d.addConcept("4-koma,yonkoma", "ёнкома,енкома,четырехкадровая,четырёхкадровая");
        d.addConcept("digital,dl-ban", "цифровая,цифровое издание,диджитал,электронная версия");
        d.addConcept("raw scan,scan", "скан,печатный скан,бумажный скан");
        d.addConcept("uncensored,decensored,unmosaic", "без цензуры,децензура,разцензурено,анценз,без мозаики");
        d.addConcept("censored", "с цензурой,цензура,зацензурено");
        d.addConcept("mosaic censorship", "мозаика,пиксельная цензура");
        d.addConcept("bar censorship", "черные полосы,чёрные полосы,полоски цензуры");
        d.addConcept("high quality,hd,highres", "высокое качество,высокое разрешение,четкий скан,чёткий скан");
        d.addConcept("low quality,lq", "низкое качество,низкое разрешение,плохой скан");
        d.addConcept("ai,ai generated", "нейросеть,ии генерация,сгенерировано ии,нейроарт");
        d.addConcept("complete,completed,finished", "завершена,завершено,закончена,полная,финал");
        d.addConcept("ongoing,wip", "онгоинг,выходит,в процессе,незавершена");
        d.addConcept("oneshot,one-shot", "ваншот,одиночная глава,сингл");
        d.addConcept("omnibus,compilation", "омнибус,сборник глав,полное собрание");
        d.addConcept("extra,omake,bonus", "экстра,омаке,бонус,дополнение,бонусная глава");
        d.addConcept("fanbook", "фанбук,справочник фанатов");
        d.addConcept("light novel", "ранобэ,лайт-новелла,новелла");
        d.addConcept("visual novel", "визуальная новелла,визуальный роман");
        d.addConcept("side story,gaiden", "побочная история,гайден,ответвление");
        d.addConcept("sequel", "сиквел,продолжение");
        d.addConcept("prequel", "приквел,предыстория");
        d.addConcept("spin-off", "спин-офф,спинофф");
        d.addConcept("remake", "ремейк,переиздание");
        d.addConcept("crossover", "кроссовер,пересечение миров");
        d.addConcept("parody", "пародия,фанфик");
        d.addConcept("original", "оригинал,оригинальная работа,авторский сюжет");
        d.addConcept("official translation", "официальный перевод,лицензия");
        d.addConcept("fan translation", "фанатский перевод,любительский перевод");
        d.addConcept("mtl,machine translation", "машинный перевод,нейроперевод,автоперевод,мтл");
        d.addConcept("raw,untranslated", "равка,без перевода,на японском");
        d.addConcept("deluxe edition", "делюкс издание,подарочное издание");
        d.addConcept("revised edition", "исправленное издание,переработанная версия");
        d.addConcept("chibi", "чиби,чибики,милые миниатюры");
        d.addConcept("moe", "моэ,милота");
        d.addConcept("realistic", "реализм,реалистичная рисовка");
        d.addConcept("retro", "ретро,винтаж,старый стиль,олдскул");
        d.addConcept("minimalism", "минимализм,минималистичный");
        d.addConcept("oil painting", "масляная живопись,масло");
        d.addConcept("ink", "тушь,чернила,графика тушью");
        d.addConcept("pastel", "пастель,пастельные тона");
        d.addConcept("neon", "неон,неоновые цвета");
        d.addConcept("monologue", "монолог,внутренний голос");
        d.addConcept("silent,wordless,no text", "без текста,немая манга,без слов");

        // ---------------------------------------------------------------------
        // 2. Core Genres & Themes (80 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("action", "экшен,экшн,боевик,драки");
        d.addConcept("adventure", "приключения,приключенческая,путешествие");
        d.addConcept("comedy", "комедия,юмор,смешная,приколы");
        d.addConcept("drama", "драма,драматическая");
        d.addConcept("fantasy", "фэнтези,фентези,волшебство,сказка");
        d.addConcept("dark fantasy", "темное фэнтези,тёмное фэнтези,мрачное фэнтези");
        d.addConcept("high fantasy", "высокое фэнтези,эпическое фэнтези");
        d.addConcept("urban fantasy", "городское фэнтези");
        d.addConcept("sci-fi,science fiction", "фантастика,научная фантастика,сай-фай");
        d.addConcept("cyberpunk", "киберпанк,кибернетика");
        d.addConcept("steampunk", "стимпанк,паропанк");
        d.addConcept("post-apocalyptic", "постапокалипсис,постапокалиптика");
        d.addConcept("dystopia", "антиутопия,дистопия");
        d.addConcept("utopia", "утопия");
        d.addConcept("horror", "ужасы,хоррор,страшилка,кошмар");
        d.addConcept("psychological", "психология,психологическая,психологический");
        d.addConcept("thriller", "триллер,напряжение,саспенс");
        d.addConcept("mystery", "мистика,тайна,загадка");
        d.addConcept("detective", "детектив,расследование,сыщик");
        d.addConcept("crime", "криминал,преступность,мафия");
        d.addConcept("noir", "нуар,мрачный детектив");
        d.addConcept("romance", "романтика,любовь,романтическая,любовная");
        d.addConcept("slice of life", "повседневность,быт,жизнь,слайс");
        d.addConcept("iyashikei,healing", "исцеление,уютная,расслабляющая,иясикей");
        d.addConcept("tragedy", "трагедия,грустная,печальная");
        d.addConcept("melodrama", "мелодрама");
        d.addConcept("satire", "сатира,ирония");
        d.addConcept("slapstick", "фарс,буффонада,дурачество");
        d.addConcept("surrealism", "сюрреализм,абсурд");
        d.addConcept("supernatural", "сверхъестественное,паранормальное");
        d.addConcept("occult", "оккультизм,оккультная,ритуалы");
        d.addConcept("folklore", "фольклор,предания,народные сказки");
        d.addConcept("mythology", "мифология,мифы,легенды");
        d.addConcept("historical", "история,историческая,прошлое");
        d.addConcept("jidaigeki", "эпоха эдо,феодальная япония,дзидайгэки");
        d.addConcept("martial arts", "боевые искусства,единоборства,кунг-фу,карате");
        d.addConcept("wuxia", "уся,китайское фэнтези");
        d.addConcept("xianxia", "сянься,культивация,бессмертные");
        d.addConcept("sports", "спорт,спортивная,соревнования");
        d.addConcept("racing", "гонки,автоспорт,дрифт");
        d.addConcept("mecha", "меха,гигантские роботы,экзоскелет");
        d.addConcept("military", "военная,армия,солдаты,милитари");
        d.addConcept("war", "война,сражения,фронт");
        d.addConcept("politics", "политика,интриги,власть");
        d.addConcept("economics", "экономика,торговля,финансы");
        d.addConcept("cooking,gourmet", "кулинария,готовка,еда,гурман");
        d.addConcept("music", "музыка,музыкальная,рок,джаз");
        d.addConcept("idol", "айдол,айдолы,эстрада,сцена");
        d.addConcept("theater", "театр,актерство,актёрство,спектакль");
        d.addConcept("painting", "живопись,рисование,искусство");
        d.addConcept("photography", "фотография,фотоаппарат,съемка");
        d.addConcept("medicine", "медицина,врачи,лечение");
        d.addConcept("workplace,office", "работа,офис,трудовые будни,карьера");
        d.addConcept("business", "бизнес,предпринимательство,компания");
        d.addConcept("farming,agriculture", "ферма,фермерство,сельское хозяйство,деревня");
        d.addConcept("fishing", "рыбалка,удочка");
        d.addConcept("camping", "кемпинг,поход,палатка");
        d.addConcept("travel", "путешествия,дорога,туризм");
        d.addConcept("survival", "выживание,дикая природа");
        d.addConcept("battle royale", "королевская битва,битва на выживание");
        d.addConcept("death game", "игра на выживание,смертельная игра");
        d.addConcept("time travel", "путешествие во времени,перемещение во времени");
        d.addConcept("time loop", "временная петля,день сурка");
        d.addConcept("parallel world", "параллельный мир,альтернативная реальность");
        d.addConcept("isekai", "исекай,попаданец,попаданка,другой мир");
        d.addConcept("reverse isekai", "обратный исекай");
        d.addConcept("regression", "регрессия,возврат в прошлое,второй шанс");
        d.addConcept("reincarnation", "реинкарнация,перерождение");
        d.addConcept("litrpg,game", "литрпг,игровая система,прокачка,уровни");
        d.addConcept("virtual reality,vr", "виртуальная реальность,вр,мморпг");
        d.addConcept("magic", "магия,заклинания,колдовство");
        d.addConcept("alchemy", "алхимия,зелья,эликсиры");
        d.addConcept("crafting", "крафт,ремесло,создание предметов");
        d.addConcept("dungeon", "подземелье,лабиринт,данж");
        d.addConcept("tower", "башня,восхождение на башню");
        d.addConcept("apocalypse", "апокалипсис,конец света,катастрофа");
        d.addConcept("zombie apocalypse", "зомби-апокалипсис,нашествие зомби");
        d.addConcept("revenge", "месть,возмездие");
        d.addConcept("redemption", "искупление,прощение");
        d.addConcept("coming of age", "взросление,юность");

        // ---------------------------------------------------------------------
        // 3. Demographics, Relationships & Personality Archetypes (62 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("shounen", "сенен,сёнен,для юношей");
        d.addConcept("shoujo", "седзе,сёдзё,для девушек");
        d.addConcept("seinen", "сейнен,сэйнэн,для взрослых мужчин");
        d.addConcept("josei", "дзесей,дзёсэй,для взрослых женщин");
        d.addConcept("kodomo", "кодомо,детская,для детей");
        d.addConcept("harem", "гарем,гаремник");
        d.addConcept("reverse harem", "обратный гарем,реверс гарем");
        d.addConcept("love triangle", "любовный треугольник");
        d.addConcept("childhood friends", "друзья детства,подруга детства,друг детства");
        d.addConcept("enemies to lovers", "от врагов к возлюбленным,от ненависти до любви");
        d.addConcept("friends to lovers", "от дружбы к любви");
        d.addConcept("slow burn", "медленное развитие,постепенные отношения");
        d.addConcept("age gap", "разница в возрасте,старше,младше");
        d.addConcept("marriage", "брак,свадьба,супружество,женитьба");
        d.addConcept("arranged marriage", "брак по расчету,брак по расчёту,договорной брак");
        d.addConcept("cohabitation", "совместная жизнь,сожительство,под одной крышей");
        d.addConcept("secret relationship", "тайные отношения,секретный роман");
        d.addConcept("unrequited love", "безответная любовь,невзаимная любовь");
        d.addConcept("first love", "первая любовь");
        d.addConcept("vanilla,pure love", "ваниль,чистая любовь,нежность");
        d.addConcept("wholesome", "доброта,душевная,теплая,тёплая,милая");
        d.addConcept("fluff,fluffy", "флафф,пушистая,сладкая романтика");
        d.addConcept("bittersweet", "горько-сладкая,светлая грусть");
        d.addConcept("angst", "ангст,переживания,тоска");
        d.addConcept("heartbreak", "разбитое сердце,расставание");
        d.addConcept("yuri,girls love", "юри,девушки,женская любовь,гла");
        d.addConcept("yaoi,boys love", "яой,мужская любовь,бл");
        d.addConcept("shoujo ai", "седзе-ай,сёдзё-ай");
        d.addConcept("shounen ai", "сенен-ай,сёнен-ай");
        d.addConcept("gender bender", "смена пола,гендер бендер");
        d.addConcept("crossdressing", "переодевание,кроссдрессинг,трап");
        d.addConcept("tomboy", "томбой,пацанка,сорванец");
        d.addConcept("otokonoko,femboy", "фембой,отоконоко,женственный парень");
        d.addConcept("tsundere", "цундэрэ,цундере,вредная но добрая");
        d.addConcept("yandere", "яндэрэ,яндере,одержимая любовь");
        d.addConcept("kuudere", "кудэрэ,кудере,холодная,сдержанная");
        d.addConcept("dandere", "дандэрэ,дандере,тихоня");
        d.addConcept("deredere", "дэрэдэрэ,дередере,ласковая");
        d.addConcept("himedere", "химэдэрэ,химедере,принцесска");
        d.addConcept("genki", "гэнки,энергичная,веселая,весёлая,жизнерадостная");
        d.addConcept("shy,timid", "скромная,застенчивая,робкая,стеснительная");
        d.addConcept("stoic", "стоик,невозмутимый,суровый");
        d.addConcept("clumsy", "неуклюжая,растяпа");
        d.addConcept("smug", "самодовольная,хитрая,ухмылка");
        d.addConcept("airhead", "рассеянная,витающая в облаках,наивная");
        d.addConcept("rival", "соперник,соперница,конкурент");
        d.addConcept("mentor", "наставник,учитель,сенсей");
        d.addConcept("master and servant", "господин и слуга,хозяин и слуга");
        d.addConcept("bodyguard", "телохранитель,защитник");
        d.addConcept("family", "семья,семейная,родные");
        d.addConcept("parenthood", "родительство,воспитание,родители");
        d.addConcept("siblings", "братья и сестры,братья и сёстры,родственники");
        d.addConcept("older sister,onee-san", "старшая сестра,онээ-сан,сестричка");
        d.addConcept("younger sister,imouto", "младшая сестра,имото,сестренка,сестрёнка");
        d.addConcept("older brother,onii-san", "старший брат,братик");
        d.addConcept("younger brother,otouto", "младший брат,братишка");
        d.addConcept("twins", "близнецы,двойняшки,близняшки");
        d.addConcept("mother,milf", "мать,мама,мамочка");
        d.addConcept("father", "отец,папа,батя");
        d.addConcept("married couple", "женатые,супруги,муж и жена,семейная пара");
        d.addConcept("widow", "вдова");
        d.addConcept("orphan", "сирота,беспризорник");

        // ---------------------------------------------------------------------
        // 4. Character Roles, Professions & Archetypes (90 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("schoolgirl,female student", "школьница,ученица");
        d.addConcept("schoolboy,male student", "школьник,ученик");
        d.addConcept("college student", "студент,студентка,университет");
        d.addConcept("transfer student", "переведенный ученик,новенькая,новенький");
        d.addConcept("class president", "староста,председатель класса");
        d.addConcept("student council", "студсовет,школьный совет");
        d.addConcept("delinquent", "хулиган,хулиганка,бунтарь,гопник");
        d.addConcept("gyaru,gal", "гяру,геру,модница");
        d.addConcept("otaku,nerd", "отаку,гик,ботаник");
        d.addConcept("gamer", "геймер,игрок,задрот");
        d.addConcept("bookworm", "книжный червь,читательница");
        d.addConcept("athlete", "спортсмен,спортсменка,атлет");
        d.addConcept("swimmer", "пловец,пловчиха,плавание");
        d.addConcept("runner", "бегун,бегунья,легкая атлетика");
        d.addConcept("swordsman", "мечник,фехтовальщик");
        d.addConcept("archer", "лучник,лучница,стрелок из лука");
        d.addConcept("mage,wizard,sorcerer", "маг,волшебник,чародей,колдун");
        d.addConcept("witch", "ведьма,ведьмочка,колдунья");
        d.addConcept("healer,cleric", "целитель,лекарь,хилер,жрец");
        d.addConcept("paladin", "паладин,святой рыцарь");
        d.addConcept("knight", "рыцарь,рыцарша");
        d.addConcept("assassin", "ассасин,убийца,наемный убийца,наёмник");
        d.addConcept("ninja,kunoichi", "ниндзя,синоби,куноити");
        d.addConcept("thief,rogue", "вор,воровка,разбойник,плут");
        d.addConcept("pirate", "пират,пиратка,корсар");
        d.addConcept("cowboy", "ковбой,дикий запад,вестерн");
        d.addConcept("investigator", "следователь,сыщик,инспектор");
        d.addConcept("police", "полиция,полицейский,полицейская,коп");
        d.addConcept("soldier", "солдат,боец,военный");
        d.addConcept("pilot", "пилот,летчик,лётчик");
        d.addConcept("sniper", "снайпер,меткий стрелок");
        d.addConcept("doctor,medic", "врач,доктор,медик");
        d.addConcept("nurse", "медсестра,санитарка");
        d.addConcept("scientist", "ученый,учёный,исследователь");
        d.addConcept("professor", "профессор,преподаватель");
        d.addConcept("teacher,sensei", "учитель,учительница,препод");
        d.addConcept("tutor", "репетитор,домашний учитель");
        d.addConcept("librarian", "библиотекарь");
        d.addConcept("maid", "горничная,служанка,мейдочка");
        d.addConcept("butler", "дворецкий,лакей");
        d.addConcept("chef,cook", "повар,шеф-повар,кулинар");
        d.addConcept("baker", "пекарь,кондитер");
        d.addConcept("barista", "бариста,кофейня");
        d.addConcept("bartender", "бармен");
        d.addConcept("waitress", "официантка,официант");
        d.addConcept("shopkeeper", "продавец,лавочник,кассир");
        d.addConcept("merchant", "торговец,купец,барыга");
        d.addConcept("blacksmith", "кузнец,оружейник");
        d.addConcept("carpenter", "плотник,столяр");
        d.addConcept("mechanic", "механик,автомеханик");
        d.addConcept("engineer", "инженер,изобретатель");
        d.addConcept("programmer", "программист,разработчик,кодер");
        d.addConcept("hacker", "хакер,взломщик");
        d.addConcept("journalist", "журналист,репортер,репортёр");
        d.addConcept("writer,author", "писатель,автор,сценарист");
        d.addConcept("mangaka", "мангака,художник манги");
        d.addConcept("artist,illustrator", "художник,иллюстратор,живописец");
        d.addConcept("musician", "музыкант,композитор");
        d.addConcept("singer", "певец,певица,вокалист");
        d.addConcept("dancer", "танцор,танцовщица,балет");
        d.addConcept("actress,actor", "актриса,актер,актёр");
        d.addConcept("model", "модель,фотомодель");
        d.addConcept("streamer,vtuber", "стример,витубер,блогер");
        d.addConcept("office lady,ol", "офисная работница,офис леди,клерк");
        d.addConcept("salaryman", "офисный работник,салариман,служащий");
        d.addConcept("boss,ceo", "босс,начальник,директор,руководитель");
        d.addConcept("secretary", "секретарь,секретарша,помощница");
        d.addConcept("lawyer", "адвокат,юрист");
        d.addConcept("judge", "судья,прокурор");
        d.addConcept("politician", "политик,министр,депутат");
        d.addConcept("priest", "священник,пастор,клирик");
        d.addConcept("nun", "монахиня,монашка");
        d.addConcept("miko,shrine maiden", "мико,жрица,служительница храма");
        d.addConcept("monk", "монах,отшельник");
        d.addConcept("exorcist", "экзорцист,изгоняющий демонов");
        d.addConcept("fortune teller", "гадалка,предсказатель,астролог");
        d.addConcept("alchemist", "алхимик,зельевар");
        d.addConcept("adventurer", "авантюрист,искатель приключений");
        d.addConcept("guild receptionist", "регистратор гильдии,секретарь гильдии");
        d.addConcept("hero", "герой,героиня,спаситель");
        d.addConcept("demon lord", "король демонов,повелитель демонов,владыка тьмы");
        d.addConcept("villain", "злодей,антагонист");
        d.addConcept("villainess", "злодейка,коварная леди");
        d.addConcept("king", "король,монарх,император");
        d.addConcept("queen", "королева,императрица");
        d.addConcept("prince", "принц,наследник");
        d.addConcept("princess", "принцесса,царевна");
        d.addConcept("noble,aristocrat", "дворянин,дворянка,аристократ,граф,герцог");
        d.addConcept("samurai", "самурай,ронин,воин");
        d.addConcept("geisha", "гейша,майко");
        d.addConcept("mercenary", "наемник,наёмник,солдат удачи");
        d.addConcept("bounty hunter", "охотник за головами");
        d.addConcept("spy", "шпион,шпионка,разведчик,агент");
        d.addConcept("yakuza,gangster", "якудза,гангстер,бандит");

        // ---------------------------------------------------------------------
        // 5. Fantasy Species, Creatures & Supernatural Beings (58 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("elf", "эльф,эльфийка,эльфийская");
        d.addConcept("dark elf", "темный эльф,тёмный эльф,темная эльфийка,тёмная эльфийка");
        d.addConcept("high elf", "высший эльф,высшая эльфийка");
        d.addConcept("dwarf", "гном,гномиха,дварф");
        d.addConcept("orc", "орк,орчиха");
        d.addConcept("goblin", "гоблин,гоблины");
        d.addConcept("troll", "тролль");
        d.addConcept("ogre", "огр,великан");
        d.addConcept("giant,giantess", "гигант,гигантша,великанша");
        d.addConcept("fairy,pixie", "фея,феечка,пикси");
        d.addConcept("spirit,elemental", "дух,элементаль,стихийный дух");
        d.addConcept("angel", "ангел,ангелочек,серафим");
        d.addConcept("fallen angel", "падший ангел");
        d.addConcept("demon,devil", "демон,демоница,дьявол,бес,черт");
        d.addConcept("succubus", "суккуб,искусительница");
        d.addConcept("incubus", "инкуб");
        d.addConcept("vampire", "вампир,вампирша,кровосос");
        d.addConcept("werewolf", "оборотень,вервольф");
        d.addConcept("beastkin,kemonomimi", "зверолюди,зверолюд,звероушки,кэмономими");
        d.addConcept("catgirl,nekomimi", "кошкодевочка,неко,нэко,девушка-кошка,кошка");
        d.addConcept("foxgirl,kitsune", "кицунэ,лисичка,девушка-лиса,лиса-оборотень");
        d.addConcept("wolfgirl", "волчица,девушка-волк");
        d.addConcept("bunnygirl,usagimimi", "зайка,крольчиха,девушка-кролик");
        d.addConcept("doggirl,inumimi", "девушка-собака,собачка,инумими");
        d.addConcept("cowgirl,holstaurus", "коровка,девушка-корова");
        d.addConcept("sheepgirl", "овечка,девушка-овца");
        d.addConcept("centaur", "кентавр,девушка-лошадь");
        d.addConcept("dragon", "дракон,драконы");
        d.addConcept("dragon girl", "дракониха,девушка-дракон,драконолюдка");
        d.addConcept("lizardman", "ящеролюд,ящер");
        d.addConcept("lamia", "ламия,девушка-змея");
        d.addConcept("arachne", "арахна,девушка-паук");
        d.addConcept("harpy", "гарпия,девушка-птица");
        d.addConcept("mermaid,siren", "русалка,сирена");
        d.addConcept("slime", "слизь,слайм,девушка-слизь");
        d.addConcept("golem", "голем,каменный страж");
        d.addConcept("android,gyroid", "андроид,гиноид,девушка-робот");
        d.addConcept("cyborg", "киборг,биоробот");
        d.addConcept("robot", "робот,автоматон,машина");
        d.addConcept("alien", "пришелец,инопланетянин,инопланетянка");
        d.addConcept("ghost,phantom", "призрак,привидение,фантом");
        d.addConcept("yokai", "екай,ёкай,японский дух");
        d.addConcept("oni", "они,японский огр");
        d.addConcept("tengu", "тэнгу,тенгу");
        d.addConcept("kappa", "каппа,водяной");
        d.addConcept("tanuki", "тануки,енот-оборотень");
        d.addConcept("yuki-onna", "юки-онна,снежная женщина");
        d.addConcept("zombie,undead", "зомби,нежить,мертвец");
        d.addConcept("skeleton", "скелет,костяной воин");
        d.addConcept("lich", "лич,повелитель нежити");
        d.addConcept("necromancer", "некромант,некромантия");
        d.addConcept("homunculus", "гомункул,искусственный человек");
        d.addConcept("chimera", "химера,гибрид");
        d.addConcept("phoenix", "феникс,огненная птица");
        d.addConcept("unicorn", "единорог");
        d.addConcept("monster girl", "монстродевочка,монстродевушка,девушка-монстр");
        d.addConcept("god,deity", "бог,божество,небожитель");
        d.addConcept("goddess", "богиня");
        d.addConcept("valkyrie", "валькирия");

        // ---------------------------------------------------------------------
        // 6. Settings, Locations & Environments (64 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("school", "школа,школьная,учеба,учёба");
        d.addConcept("high school", "старшая школа,старшеклассники");
        d.addConcept("middle school", "средняя школа");
        d.addConcept("academy", "академия,магическая академия");
        d.addConcept("university", "университет,вуз,колледж,кампус");
        d.addConcept("classroom", "класс,классная комната,парта");
        d.addConcept("rooftop", "крыша,школьная крыша");
        d.addConcept("infirmary", "медпункт,школьный лазарет");
        d.addConcept("gymnasium", "спортзал,гимнастический зал");
        d.addConcept("swimming pool", "бассейн,плавательный бассейн");
        d.addConcept("library", "библиотека,читальный зал");
        d.addConcept("dormitory", "общежитие,общага");
        d.addConcept("clubroom", "клубная комната,кружок,школьный клуб");
        d.addConcept("home,house", "дом,домашняя,жилище");
        d.addConcept("apartment", "квартира,комната");
        d.addConcept("bedroom", "спальня,кровать");
        d.addConcept("kitchen", "кухня,готовка дома");
        d.addConcept("bathroom", "ванная,душ");
        d.addConcept("onsen,hot spring", "онсэн,онсен,горячие источники,источники");
        d.addConcept("sento,public bath", "сэнто,сенто,баня,общественная баня");
        d.addConcept("beach", "пляж,побережье,море,берег");
        d.addConcept("ocean,sea", "океан,море,подводный мир");
        d.addConcept("island", "остров,необитаемый остров");
        d.addConcept("desert", "пустыня,пески,оазис");
        d.addConcept("forest", "лес,чаща,роща");
        d.addConcept("jungle", "джунгли,тропики");
        d.addConcept("mountain", "горы,гора,вершина");
        d.addConcept("glacier", "ледник,льды,арктика");
        d.addConcept("cave", "пещера,грот");
        d.addConcept("underground", "подземка,подземелья,катакомбы");
        d.addConcept("volcano", "вулкан,лава");
        d.addConcept("sky,clouds", "небо,облака,небеса");
        d.addConcept("space,outer space", "космос,галактика,вселенная");
        d.addConcept("spaceship", "космический корабль,звездолет,звездолёт");
        d.addConcept("space station", "космическая станция,орбита");
        d.addConcept("planet", "планета,чужая планета");
        d.addConcept("moon", "луна,лунная ночь,полнолуние");
        d.addConcept("castle", "замок,цитадель");
        d.addConcept("palace", "дворец,тронный зал");
        d.addConcept("fortress", "крепость,бастион");
        d.addConcept("ruins", "руины,древние развалины");
        d.addConcept("temple", "храм,святилище");
        d.addConcept("shrine", "синтоистский храм,тории,святыня");
        d.addConcept("church,cathedral", "церковь,собор,часовня");
        d.addConcept("village", "деревня,село,поселок");
        d.addConcept("town", "городок,провинция");
        d.addConcept("city,metropolis", "город,мегаполис,улицы");
        d.addConcept("skyscraper", "небоскреб,небоскрёб,высотка");
        d.addConcept("subway,metro", "метро,метрополитен,подземный поезд");
        d.addConcept("train", "поезд,электричка,вокзал");
        d.addConcept("bus", "автобус,остановка");
        d.addConcept("tavern,inn", "таверна,трактир,постоялый двор");
        d.addConcept("cafe", "кафе,кофейня,кондитерская");
        d.addConcept("restaurant", "ресторан,столовая");
        d.addConcept("bakery", "пекарня,булочная");
        d.addConcept("bar,pub", "бар,паб,изакая");
        d.addConcept("hospital", "больница,клиника,палата");
        d.addConcept("laboratory", "лаборатория,научный центр");
        d.addConcept("factory", "завод,фабрика,цех");
        d.addConcept("prison", "тюрьма,темница,камера");
        d.addConcept("arena,colosseum", "арена,колизей,турнир");
        d.addConcept("amusement park", "парк развлечений,аттракционы,колесо обозрения");
        d.addConcept("festival,matsuri", "фестиваль,мацури,праздник,ярмарка");
        d.addConcept("fireworks", "фейерверк,салют");
        d.addConcept("graveyard,cemetery", "кладбище,погост");
        d.addConcept("haunted house", "дом с привидениями,проклятый дом");

        // ---------------------------------------------------------------------
        // 7. Clothing, Outfits & Accessories (78 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("school uniform", "школьная форма,форма ученицы");
        d.addConcept("sailor uniform,serafuku", "матроска,сейлор фуку");
        d.addConcept("blazer", "пиджак,блейзер");
        d.addConcept("gym uniform,bloomers", "спортивная форма,блумерсы,физкультурная форма");
        d.addConcept("tracksuit", "спортивный костюм,треники");
        d.addConcept("swimsuit", "купальник,пляжная одежда");
        d.addConcept("bikini", "бикини,раздельный купальник");
        d.addConcept("school swimsuit,sukumizu", "школьный купальник,сукумидзу");
        d.addConcept("one-piece swimsuit", "слитный купальник,закрытый купальник");
        d.addConcept("kimono", "кимоно,японское платье");
        d.addConcept("yukata", "юката,летнее кимоно");
        d.addConcept("hakama", "хакама");
        d.addConcept("qipao,china dress", "ципао,китайское платье");
        d.addConcept("hanbok", "ханбок,корейский костюм");
        d.addConcept("maid outfit", "костюм горничной,форма горничной");
        d.addConcept("butler suit", "костюм дворецкого,фрак");
        d.addConcept("nurse uniform", "форма медсестры,халат медсестры");
        d.addConcept("police uniform", "полицейская форма,форма полиции");
        d.addConcept("military uniform", "военная форма,мундир");
        d.addConcept("pilot suit,plugsuit", "костюм пилота,комбинезон пилота");
        d.addConcept("spacesuit", "скафандр,космический костюм");
        d.addConcept("armor", "броня,доспехи,латы");
        d.addConcept("chainmail", "кольчуга");
        d.addConcept("robe", "мантия,балахон");
        d.addConcept("cloak,cape", "плащ,накидка,манто");
        d.addConcept("wizard hat", "шляпа волшебника,ведьмина шляпа,колпак");
        d.addConcept("crown,tiara", "корона,тиара,диадема");
        d.addConcept("helmet", "шлем,каска");
        d.addConcept("dress", "платье,сарафан");
        d.addConcept("wedding dress", "свадебное платье,фата,невеста");
        d.addConcept("evening gown", "вечернее платье,бальное платье");
        d.addConcept("sundress", "летнее платье,сарафанчик");
        d.addConcept("gothic lolita", "готическая лолита,готика");
        d.addConcept("sweet lolita", "сладкая лолита,рюши");
        d.addConcept("punk", "панк,рокерский стиль");
        d.addConcept("streetwear", "уличная мода,кэжуал,повседневная одежда");
        d.addConcept("hoodie", "худи,толстовка,кофта с капюшоном");
        d.addConcept("sweater", "свитер,джемпер,вязаный свитер");
        d.addConcept("cardigan", "кардиган,кофта");
        d.addConcept("turtleneck", "водолазка");
        d.addConcept("shirt", "рубашка,сорочка");
        d.addConcept("blouse", "блузка,блуза");
        d.addConcept("t-shirt", "футболка,майка");
        d.addConcept("tank top", "топ,топик");
        d.addConcept("vest", "жилет,жилетка");
        d.addConcept("suit,business suit", "деловой костюм,строгий костюм");
        d.addConcept("tuxedo", "смокинг");
        d.addConcept("necktie", "галстук");
        d.addConcept("bow tie", "бабочка,галстук-бабочка");
        d.addConcept("scarf", "шарф,шарфик");
        d.addConcept("coat,trench coat", "пальто,тренч,шинель");
        d.addConcept("jacket", "куртка,ветровка,бомбер");
        d.addConcept("leather jacket", "кожанка,кожаная куртка,косуха");
        d.addConcept("skirt", "юбка");
        d.addConcept("miniskirt", "мини-юбка,короткая юбка");
        d.addConcept("pleated skirt", "плиссированная юбка,юбка в складку");
        d.addConcept("shorts", "шорты,шортики");
        d.addConcept("jeans", "джинсы,деним");
        d.addConcept("trousers,pants", "брюки,штаны");
        d.addConcept("leggings", "леггинсы,лосины");
        d.addConcept("pantyhose,tights", "колготки,капроновые колготки");
        d.addConcept("stockings,thighhighs", "чулки,гольфы выше колена,ботфорты");
        d.addConcept("knee socks", "гольфы,гетры");
        d.addConcept("socks", "носки,носочки");
        d.addConcept("barefoot", "босиком,босые ноги");
        d.addConcept("boots", "сапоги,ботинки");
        d.addConcept("high heels", "каблуки,туфли на каблуках,шпильки");
        d.addConcept("sneakers", "кроссовки,кеды");
        d.addConcept("sandals,geta", "сандалии,гэта,шлепки");
        d.addConcept("glasses,megane", "очки,в очках,очкарик");
        d.addConcept("sunglasses", "солнечные очки,темные очки");
        d.addConcept("eyepatch", "повязка на глаз,пиратская повязка");
        d.addConcept("gloves", "перчатки,варежки");
        d.addConcept("hat,cap,beret", "шляпа,кепка,берет,шапка");
        d.addConcept("ribbon,hairband", "лента,бантик,ободок,заколка");
        d.addConcept("choker,necklace", "чокер,ожерелье,кулон,цепочка");
        d.addConcept("earrings", "серьги,сережки,серёжки");
        d.addConcept("apron", "фартук,передник");
        d.addConcept("lab coat", "белый халат,лабораторный халат");
        d.addConcept("pajamas", "пижама,домашний костюм");
        d.addConcept("lingerie", "нижнее белье,нижнее бельё,кружево");
        d.addConcept("corset", "корсет");
        d.addConcept("bodysuit,leotard", "боди,купальник гимнастический,обтягивающий костюм");
        d.addConcept("latex", "латекс,винил");
        d.addConcept("bunny suit", "костюм зайки,костюм кролика");
        d.addConcept("cheerleader", "чирлидер,группа поддержки");
        d.addConcept("santa costume", "костюм санты,новогодний костюм");
        d.addConcept("halloween costume", "хэллоуин,костюм на хэллоуин");

        // ---------------------------------------------------------------------
        // 8. Physical Traits, Hair, Eyes & Expressions (56 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("long hair", "длинные волосы,длинноволосая");
        d.addConcept("short hair", "короткие волосы,короткая стрижка");
        d.addConcept("medium hair", "волосы средней длины,каре");
        d.addConcept("twintails", "два хвостика,хвостики,твинтейлы");
        d.addConcept("ponytail", "хвост,конский хвост");
        d.addConcept("braid", "коса,косичка,косички");
        d.addConcept("hair bun,odango", "пучок,оданго,гулька");
        d.addConcept("bob cut", "боб,стрижка каре");
        d.addConcept("bangs", "челка,чёлка");
        d.addConcept("ahoge", "ахогэ,антенка на голове");
        d.addConcept("wavy hair,curly hair", "волнистые волосы,кудрявые волосы,локоны");
        d.addConcept("straight hair", "прямые волосы");
        d.addConcept("blonde hair", "блондинка,блондин,светлые волосы,русые волосы");
        d.addConcept("black hair", "брюнетка,брюнет,черные волосы,чёрные волосы");
        d.addConcept("brown hair", "шатенка,шатен,каштановые волосы");
        d.addConcept("red hair,ginger", "рыжая,рыжие волосы,красные волосы");
        d.addConcept("silver hair,white hair", "белые волосы,седые волосы,серебристые волосы,пепельные волосы");
        d.addConcept("blue hair", "синие волосы,голубые волосы");
        d.addConcept("green hair", "зеленые волосы,зелёные волосы");
        d.addConcept("pink hair", "розовые волосы");
        d.addConcept("purple hair", "фиолетовые волосы,сиреневые волосы");
        d.addConcept("orange hair", "оранжевые волосы");
        d.addConcept("multicolored hair", "разноцветные волосы,двухцветные волосы");
        d.addConcept("blue eyes", "голубые глаза,синие глаза");
        d.addConcept("red eyes", "красные глаза,алые глаза");
        d.addConcept("green eyes", "зеленые глаза,зелёные глаза,изумрудные глаза");
        d.addConcept("yellow eyes,golden eyes", "желтые глаза,жёлтые глаза,золотые глаза,янтарные глаза");
        d.addConcept("purple eyes", "фиолетовые глаза");
        d.addConcept("heterochromia", "гетерохромия,разные глаза");
        d.addConcept("tall", "высокая,высокий,высокий рост");
        d.addConcept("petite,short", "миниатюрная,невысокая,маленький рост");
        d.addConcept("muscular", "мускулистая,мускулистый,атлетичная,качок");
        d.addConcept("curvy", "пышная,аппетитные формы");
        d.addConcept("tan,dark skin", "загорелая,загар,темная кожа,тёмная кожа,смуглая");
        d.addConcept("pale skin", "бледная кожа,белоснежная кожа");
        d.addConcept("freckles", "веснушки,конопушки");
        d.addConcept("scar", "шрам,шрамы");
        d.addConcept("tattoo", "татуировка,тату,татуировки");
        d.addConcept("wings", "крылья,крылатая");
        d.addConcept("horns", "рога,рожки,рогатая");
        d.addConcept("tail", "хвост животного,хвостик");
        d.addConcept("animal ears", "звериные уши,ушки");
        d.addConcept("pointy ears", "острые уши,эльфийские уши");
        d.addConcept("fangs", "клыки,клычок");
        d.addConcept("blush", "румянец,смущение,краснеет");
        d.addConcept("smile", "улыбка,улыбается");
        d.addConcept("crying,tears", "слезы,слёзы,плач,плачет");
        d.addConcept("angry", "злость,гнев,сердитая");
        d.addConcept("surprised", "удивление,шок");
        d.addConcept("sleepy", "сонная,сон,зевает");
        d.addConcept("makeup", "макияж,косметика,помада");
        d.addConcept("piercing", "пирсинг");
        d.addConcept("beauty mark,mole", "родинка,мушка");
        d.addConcept("bandages", "бинты,перевязка");
        d.addConcept("prosthetic", "протез,механическая рука");
        d.addConcept("halo", "нимб,ореол");

        // ---------------------------------------------------------------------
        // 9. Weapons, Objects, Vehicles, Animals, Food & Nature (74 concepts)
        // ---------------------------------------------------------------------
        d.addConcept("sword", "меч,клинок");
        d.addConcept("katana", "катана,японский меч");
        d.addConcept("dagger,knife", "кинжал,нож,ножик");
        d.addConcept("spear,lance", "копье,копьё,пика,алебарда");
        d.addConcept("axe", "топор,секира");
        d.addConcept("hammer", "молот,кувалда");
        d.addConcept("bow", "лук,стрелы");
        d.addConcept("crossbow", "арбалет");
        d.addConcept("gun,firearm", "оружие,огнестрел,пушка");
        d.addConcept("pistol,revolver", "пистолет,револьвер");
        d.addConcept("rifle", "винтовка,автомат");
        d.addConcept("shotgun", "дробовик,ружье,ружьё");
        d.addConcept("sniper rifle", "снайперская винтовка");
        d.addConcept("magic staff,wand", "посох,волшебная палочка,жезл");
        d.addConcept("shield", "щит");
        d.addConcept("whip", "кнут,хлыст,плеть");
        d.addConcept("scythe", "коса смерти,боевая коса");
        d.addConcept("chains", "цепи,оковы");
        d.addConcept("book,grimoire", "книга,гримуар,фолиант");
        d.addConcept("scroll", "свиток");
        d.addConcept("letter", "письмо,послание,конверт");
        d.addConcept("diary", "дневник,записи");
        d.addConcept("smartphone,phone", "смартфон,телефон,мобильник");
        d.addConcept("computer,laptop", "компьютер,ноутбук,пк");
        d.addConcept("camera", "камера,фотоаппарат");
        d.addConcept("mirror", "зеркало,отражение");
        d.addConcept("key", "ключ,отмычка");
        d.addConcept("lantern", "фонарь,лампа,свеча");
        d.addConcept("umbrella", "зонт,зонтик");
        d.addConcept("guitar", "гитара,электрогитара");
        d.addConcept("piano", "пианино,рояль,фортепиано");
        d.addConcept("violin", "скрипка");
        d.addConcept("flute", "флейта");
        d.addConcept("drums", "барабаны,ударные");
        d.addConcept("car", "машина,автомобиль,тачка");
        d.addConcept("motorcycle", "мотоцикл,байк");
        d.addConcept("bicycle", "велосипед,велик");
        d.addConcept("ship,boat", "корабль,лодка,яхта,парусник");
        d.addConcept("airplane", "самолет,самолёт,истребитель");
        d.addConcept("cat", "кот,кошка,котенок,котёнок,котик");
        d.addConcept("dog", "собака,пес,пёс,щенок");
        d.addConcept("fox", "лиса,лис,лисенок");
        d.addConcept("wolf", "волк,волчонок");
        d.addConcept("rabbit,bunny", "кролик,заяц");
        d.addConcept("bird", "птица,птичка");
        d.addConcept("crow,raven", "ворон,ворона");
        d.addConcept("owl", "сова,филин");
        d.addConcept("butterfly", "бабочка,мотылек");
        d.addConcept("fish", "рыба,рыбка,карп");
        d.addConcept("horse", "лошадь,конь");
        d.addConcept("bear", "медведь,мишка");
        d.addConcept("deer", "олень,олененок");
        d.addConcept("tea", "чай,чаепитие,матча");
        d.addConcept("coffee", "кофе,эспрессо,латте");
        d.addConcept("ramen", "рамен,рамэн,лапша");
        d.addConcept("sushi", "суши,роллы,сашими");
        d.addConcept("bento", "бэнто,бенто,обед");
        d.addConcept("curry", "карри");
        d.addConcept("cake,sweets,dessert", "торт,сладости,десерт,пирожное");
        d.addConcept("chocolate", "шоколад,конфеты");
        d.addConcept("ice cream", "мороженое");
        d.addConcept("alcohol,sake", "алкоголь,саке,сакэ,пиво,вино");
        d.addConcept("spring", "весна,весенняя");
        d.addConcept("summer", "лето,летняя,жара,каникулы");
        d.addConcept("autumn,fall", "осень,осенняя,листопад");
        d.addConcept("winter", "зима,зимняя,снег,мороз");
        d.addConcept("rain", "дождь,ливень,дождливый");
        d.addConcept("thunderstorm", "гроза,молния,буря");
        d.addConcept("snowstorm,blizzard", "метель,вьюга,снегопад");
        d.addConcept("sunset", "закат,вечернее небо");
        d.addConcept("sunrise", "рассвет,утро,восход");
        d.addConcept("night", "ночь,ночная,полночь");
        d.addConcept("cherry blossoms,sakura", "сакура,цветение сакуры,лепестки");
        d.addConcept("starry sky", "звездное небо,звёздное небо,звезды,звёзды");

        d.buildIndexes();
        return d;
    }();
    return dict;
}

QStringList TagSynonymDictionary::englishTagsForRussian(const QString& query) const {
    if (!containsCyrillic(query)) {
        return {};
    }
    const QString nk = normalizeSynonymKey(query);
    if (nk.isEmpty()) {
        return {};
    }

    std::vector<int> matchedIds;
    auto collectIds = [&](const std::vector<int>& ids) {
        for (int id : ids) {
            if (std::find(matchedIds.begin(), matchedIds.end(), id) == matchedIds.end()) {
                matchedIds.push_back(id);
            }
        }
    };

    const auto exactIt = exactRuIndex_.constFind(nk);
    if (exactIt != exactRuIndex_.constEnd()) {
        collectIds(exactIt.value());
    } else {
        const QString sk = stemRussianPhrase(nk);
        const auto stemIt = stemRuIndex_.constFind(sk);
        if (stemIt != stemRuIndex_.constEnd()) {
            collectIds(stemIt.value());
        }
    }

    QStringList out;
    for (int id : matchedIds) {
        for (const QString& en : concepts_[static_cast<std::size_t>(id)].englishForms) {
            if (!out.contains(en)) {
                out.append(en);
            }
        }
    }
    return out;
}

QStringList TagSynonymDictionary::russianSynonymsForEnglish(const QString& englishTag) const {
    const QString nk = normalizeSynonymKey(englishTag);
    if (nk.isEmpty()) {
        return {};
    }
    const auto it = exactEnIndex_.constFind(nk);
    if (it == exactEnIndex_.constEnd()) {
        return {};
    }
    QStringList out;
    for (int id : it.value()) {
        for (const QString& ru : concepts_[static_cast<std::size_t>(id)].russianForms) {
            if (!out.contains(ru)) {
                out.append(ru);
            }
        }
    }
    return out;
}

QStringList expandRussianTagSynonyms(const QString& term) {
    return TagSynonymDictionary::builtin().englishTagsForRussian(term);
}

}  // namespace mma::core
