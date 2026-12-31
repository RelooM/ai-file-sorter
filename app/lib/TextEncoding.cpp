#include "TextEncoding.hpp"
#include "CategoryLanguage.hpp"

#include <QChar>
#include <QList>
#include <QString>
#include <QStringDecoder>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>
#include <utility>
#include <vector>

namespace {
std::optional<QString> decode(std::string_view text)
{
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    QString result = decoder(QByteArrayView(text.data(), static_cast<qsizetype>(text.size())));
    if (decoder.hasError()) return std::nullopt;
    return result;
}

bool is_mark(char32_t ch)
{
    const auto category = QChar::category(ch);
    return category == QChar::Mark_NonSpacing || category == QChar::Mark_SpacingCombining ||
           category == QChar::Mark_Enclosing;
}

using WordSpan = std::pair<std::size_t, std::size_t>;

/** Begin/end of each token with a letter and no digit; tokens are split by whitespace or '_'. */
std::vector<WordSpan> word_spans(const std::u32string& text)
{
    std::vector<WordSpan> words;
    std::size_t begin = 0;
    bool letter = false;
    bool digit = false;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || QChar::isSpace(text[i]) || text[i] == U'_') {
            if (letter && !digit) words.emplace_back(begin, i);
            begin = i + 1;
            letter = digit = false;
        } else if (QChar::isLetter(text[i])) {
            letter = true;
        } else if (QChar::isDigit(text[i])) {
            digit = true;
        }
    }
    return words;
}

void trim_dangling_separators(std::u32string& text)
{
    constexpr std::u32string_view kSeparators = U"_-\u2013\u2014,;:&/.";
    while (!text.empty() && (QChar::isSpace(text.back()) || kSeparators.find(text.back()) != std::u32string_view::npos)) {
        text.pop_back();
    }
}

void cut_unclosed_bracket(std::u32string& text)
{
    std::vector<std::size_t> open;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == U'(' || text[i] == U'[') {
            open.push_back(i);
        } else if (!open.empty() && text[i] == (text[open.back()] == U'(' ? U')' : U']')) {
            open.pop_back();
        }
    }
    if (open.empty()) return;
    // Never cut away the only remaining word; drop just the bracket then.
    if (word_spans(text.substr(0, open.front())).empty()) {
        text.erase(open.front(), 1);
    } else {
        text.resize(open.front());
    }
}

/** Lowercase words of a language that join others and must not end a label, separated by spaces. */
std::u16string_view connectors(CategoryLanguage language)
{
    switch (language) {
    case CategoryLanguage::Afrikaans: return u"en of vir van met die 'n in na";
    case CategoryLanguage::Akan: return u"ne anaa ma";
    case CategoryLanguage::Albanian: return u"dhe ose për e të i me në nga";
    case CategoryLanguage::Amharic: return u"እና ወይም";
    case CategoryLanguage::Arabic: return u"و أو في من إلى على مع عن";
    case CategoryLanguage::Armenian: return u"և եւ ու կամ համար";
    case CategoryLanguage::Assamese: return u"আৰু বা অথবা বাবে";
    case CategoryLanguage::Azerbaijani: return u"və ya yaxud üçün ilə";
    case CategoryLanguage::Basque: return u"eta edo";
    case CategoryLanguage::Belarusian: return u"і й або ці для з са у ў на па ад да";
    case CategoryLanguage::Bengali: return u"এবং ও বা আর অথবা জন্য";
    case CategoryLanguage::Bhojpuri: return u"आ आउर या के का की में खातिर";
    case CategoryLanguage::Bosnian: return u"i ili za od u na s sa iz";
    case CategoryLanguage::Bulgarian: return u"и или за от на в във с със по до";
    case CategoryLanguage::Burmese: return u"နှင့် နဲ့ သို့မဟုတ် အတွက်";
    case CategoryLanguage::Catalan: return u"i o per de del dels la el els les a al amb en";
    case CategoryLanguage::Corsican: return u"è e o di da per in cù";
    case CategoryLanguage::Croatian: return u"i ili za od u na s sa iz";
    case CategoryLanguage::Czech: return u"a i nebo či pro z ze v ve na s se k ke o od do po";
    case CategoryLanguage::Danish: return u"og eller til af fra for med i på en et den det";
    case CategoryLanguage::Dutch: return u"en of van voor met het de een in op uit naar te ter bij tot";
    case CategoryLanguage::English: return u"and or of for the a an to in on with by from at";
    case CategoryLanguage::Esperanto: return u"kaj aŭ por de la en kun el";
    case CategoryLanguage::Estonian: return u"ja või ning";
    case CategoryLanguage::Finnish: return u"ja tai sekä eli";
    case CategoryLanguage::French: return u"et ou de du des la le les un une pour avec au aux à en dans sur par sans";
    case CategoryLanguage::Frisian: return u"en of fan foar mei de it yn";
    case CategoryLanguage::Galician: return u"e ou de do da dos das para con en o a os as por";
    case CategoryLanguage::Georgian: return u"და ან";
    case CategoryLanguage::German: return u"und oder für von vom mit der die das des den dem ein eine zu zum zur im in am an auf aus bei";
    case CategoryLanguage::Greek: return u"και κι ή για με σε από του της των το τα ο η οι στο στη στην στα στις";
    case CategoryLanguage::Gujarati: return u"અને કે અથવા માટે ના ની નો નું માં";
    case CategoryLanguage::HaitianCreole: return u"ak epi oswa ou pou nan de";
    case CategoryLanguage::Hausa: return u"da ko na ta don";
    case CategoryLanguage::Hebrew: return u"או של עם על את";
    case CategoryLanguage::Hindi: return u"और या व एवं तथा का के की को में से पर लिए";
    case CategoryLanguage::Hungarian: return u"és vagy a az";
    case CategoryLanguage::Icelandic: return u"og eða fyrir af á í með til frá um úr";
    case CategoryLanguage::Igbo: return u"na ma maka nke";
    case CategoryLanguage::Indonesian: return u"dan atau untuk dari di dengan ke yang";
    case CategoryLanguage::Irish: return u"agus nó de do i le an na ar";
    case CategoryLanguage::Italian: return u"e ed o di da del dello della dei degli delle per con in il lo la i gli le a al alla su";
    case CategoryLanguage::Japanese: return u"と や の および 及び または";
    case CategoryLanguage::Javanese: return u"lan utawa kanggo saka ing";
    case CategoryLanguage::Kannada: return u"ಮತ್ತು ಅಥವಾ ಹಾಗೂ";
    case CategoryLanguage::Kazakh: return u"және мен бен пен немесе үшін";
    case CategoryLanguage::Khmer: return u"និង ឬ សម្រាប់ នៃ";
    case CategoryLanguage::Kinyarwanda: return u"na cyangwa ya wa za mu";
    case CategoryLanguage::Korean: return u"및 와 과 또는 혹은 그리고 의";
    case CategoryLanguage::Kurdish: return u"û an ji bo de li و یان بۆ لە";
    case CategoryLanguage::Kyrgyz: return u"жана же менен үчүн";
    case CategoryLanguage::Lao: return u"ແລະ ຫຼື ສຳລັບ ຂອງ";
    case CategoryLanguage::Latvian: return u"un vai par no ar uz";
    case CategoryLanguage::Lithuanian: return u"ir ar arba iš su į dėl";
    case CategoryLanguage::Luxembourgish: return u"an oder fir vun mat den de d' am";
    case CategoryLanguage::Macedonian: return u"и или за од на во со";
    case CategoryLanguage::Malay: return u"dan atau untuk dari di dengan ke yang";
    case CategoryLanguage::Malayalam: return u"അല്ലെങ്കിൽ അഥവാ ഒപ്പം കൂടാതെ";
    case CategoryLanguage::Maltese: return u"u jew għal ta' ta fi";
    case CategoryLanguage::Marathi: return u"आणि व किंवा चा ची चे साठी";
    case CategoryLanguage::Mongolian: return u"ба болон эсвэл буюу";
    case CategoryLanguage::Nepali: return u"र वा तथा को का की लागि मा";
    case CategoryLanguage::Norwegian: return u"og eller til av fra for med i på en et den det";
    case CategoryLanguage::Odia: return u"ଓ ଏବଂ ବା କିମ୍ବା ପାଇଁ";
    case CategoryLanguage::Pashto: return u"او یا د په لپاره";
    case CategoryLanguage::Persian: return u"و یا برای از در با به";
    case CategoryLanguage::Polish: return u"i oraz lub albo dla z ze w we na do od o po";
    case CategoryLanguage::Portuguese: return u"e ou de do da dos das para por com em no na nos nas o a os as";
    case CategoryLanguage::Punjabi: return u"ਅਤੇ ਤੇ ਜਾਂ ਦਾ ਦੇ ਦੀ ਲਈ ਵਿੱਚ";
    case CategoryLanguage::Romanian: return u"și şi sau de pentru cu din la în";
    case CategoryLanguage::Russian: return u"и или для в во с со на от по из к о об";
    case CategoryLanguage::Serbian: return u"i ili za od u na s sa iz и или за од у на с са из";
    case CategoryLanguage::SimplifiedChinese: return u"和 与 及 或 的 以及";
    case CategoryLanguage::Sindhi: return u"يا جو جي لاءِ";
    case CategoryLanguage::Sinhala: return u"සහ හා හෝ සඳහා";
    case CategoryLanguage::Slovak: return u"a i alebo či pre z zo v vo na s so k od do o po";
    case CategoryLanguage::Slovenian: return u"in ali za od iz v na s z";
    case CategoryLanguage::Somali: return u"iyo ama ee u";
    case CategoryLanguage::Spanish: return u"y e o u de del la el los las para con en por a al un una";
    case CategoryLanguage::Swahili: return u"na au ya wa za la kwa";
    case CategoryLanguage::Swedish: return u"och eller för av från till med i på en ett den det";
    case CategoryLanguage::Tagalog: return u"at o ng sa para mga ang";
    case CategoryLanguage::Tamil: return u"மற்றும் அல்லது";
    case CategoryLanguage::Telugu: return u"మరియు లేదా";
    case CategoryLanguage::Thai: return u"และ หรือ ของ สำหรับ";
    case CategoryLanguage::TraditionalChinese: return u"和 與 及 或 的 以及";
    case CategoryLanguage::Turkish: return u"ve veya ya da ile için";
    case CategoryLanguage::Ukrainian: return u"і й та або чи для з із зі в у на від по до";
    case CategoryLanguage::Urdu: return u"اور یا کا کے کی میں سے لیے";
    case CategoryLanguage::Uyghur: return u"ۋە ياكى ئۈچۈن";
    case CategoryLanguage::Uzbek: return u"va yoki uchun bilan";
    case CategoryLanguage::Vietnamese: return u"và hoặc của cho với trong từ";
    case CategoryLanguage::Welsh: return u"a ac neu i o ar yn y yr";
    case CategoryLanguage::Xhosa: return u"kunye okanye";
    case CategoryLanguage::Yoruba: return u"àti tàbí fún ti";
    case CategoryLanguage::Zulu: return u"kanye noma";
    case CategoryLanguage::Count: break;
    }
    return {};
}

bool is_connector(const std::u32string& word, CategoryLanguage language)
{
    const QString token = QString::fromUcs4(word.data(), static_cast<qsizetype>(word.size()))
                              .normalized(QString::NormalizationForm_C);
    const QString lowered = token.toLower();
    // All-caps tokens are names or codes: "Trip LA", "Vitamin E".
    if (token != lowered && token == token.toUpper()) return false;
    const auto entries = connectors(language);
    return QStringView(entries.data(), static_cast<qsizetype>(entries.size()))
        .split(u' ').contains(QStringView(lowered));
}

/** True when text holds more than separators, numbers and codes like "A01". */
bool names_something(const std::u32string& text)
{
    if (!word_spans(text).empty()) return true;
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (QChar::isLetter(text[i - 1]) && QChar::isLetter(text[i])) return true;
    }
    return false;
}

void drop_trailing_connector(std::u32string& text, CategoryLanguage language)
{
    const auto words = word_spans(text);
    if (words.empty() || words.back().second != text.size()) return;
    const auto [begin, end] = words.back();
    if (is_connector(text.substr(begin, end - begin), language) && names_something(text.substr(0, begin))) {
        text.resize(begin);
    }
}
}

std::optional<double> TextEncoding::parse_number(std::string_view text)
{
    std::istringstream stream{std::string(text)};
    stream.imbue(std::locale::classic());
    double number = 0;
    if (!(stream >> number) || !std::isfinite(number)) return std::nullopt;
    stream >> std::ws;
    if (!stream.eof()) return std::nullopt;
    return number;
}

bool TextEncoding::contains_letter(std::string_view text)
{
    const auto decoded = decode(text);
    if (!decoded) return false;
    const auto scalars = decoded->toUcs4();
    return std::any_of(scalars.begin(), scalars.end(), [](char32_t ch) { return QChar::isLetter(ch); });
}

bool TextEncoding::label_within_limits(std::string_view text)
{
    constexpr qsizetype kMaxLabelGraphemes = 80;
    constexpr qsizetype kMaxComponentUnits = 255;
    const auto decoded = decode(text);
    if (!decoded) return false;
#ifdef _WIN32
    if (decoded->size() > kMaxComponentUnits) return false;
#else
    if (text.size() > static_cast<std::size_t>(kMaxComponentUnits)) return false;
#endif
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, *decoded);
    qsizetype count = 0;
    while (finder.toNextBoundary() != -1) {
        if (++count > kMaxLabelGraphemes) return false;
    }
    return true;
}

std::string TextEncoding::place_slug(std::string_view text)
{
    const auto decoded = decode(text);
    if (!decoded) return {};
    QString output;
    bool separator = true;
    for (char32_t ch : decoded->normalized(QString::NormalizationForm_C).toLower().toUcs4()) {
        if (QChar::isLetterOrNumber(ch) || (!separator && is_mark(ch))) {
            output.append(QString::fromUcs4(&ch, 1));
            separator = false;
        } else if (!separator) {
            output.append(QLatin1Char('_'));
            separator = true;
        }
    }
    if (output.endsWith(QLatin1Char('_'))) output.chop(1);
    return output.toUtf8().toStdString();
}

std::string TextEncoding::limit_label_words(std::string_view label, int max_words)
{
    return limit_label_words(label, max_words, CategoryLanguage::English);
}

std::string TextEncoding::limit_label_words(std::string_view label, int max_words, CategoryLanguage language)
{
    std::string original(label);
    if (max_words <= 0) return original;
    const auto decoded = decode(label);
    if (!decoded) return original;
    const auto scalars = decoded->toUcs4();
    std::u32string text(scalars.begin(), scalars.end());

    const auto words = word_spans(text);
    if (words.size() <= static_cast<std::size_t>(max_words)) return original;
    text.resize(words[static_cast<std::size_t>(max_words) - 1].second);

    for (std::u32string previous; previous != text;) {
        previous = text;
        trim_dangling_separators(text);
        cut_unclosed_bracket(text);
        drop_trailing_connector(text, language);
    }
    return QString::fromUcs4(text.data(), static_cast<qsizetype>(text.size())).toUtf8().toStdString();
}
