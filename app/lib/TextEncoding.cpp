#include "TextEncoding.hpp"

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

/** Begin/end of each token containing a letter; tokens are split by whitespace or '_'. */
std::vector<WordSpan> word_spans(const std::u32string& text)
{
    std::vector<WordSpan> words;
    std::size_t begin = 0;
    bool letter = false;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || QChar::isSpace(text[i]) || text[i] == U'_') {
            if (letter) words.emplace_back(begin, i);
            begin = i + 1;
            letter = false;
        } else if (QChar::isLetter(text[i])) {
            letter = true;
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

bool is_connector(const std::u32string& word)
{
    static constexpr std::u16string_view kConnectors[] = {
        // English
        u"and", u"or", u"of", u"for", u"the", u"a", u"an", u"to", u"in", u"on", u"with", u"by", u"from", u"at",
        // German
        u"und", u"oder", u"f\u00fcr", u"von", u"mit", u"der", u"die", u"das", u"des", u"zu", u"im",
        // French, Spanish, Italian, Portuguese
        u"et", u"ou", u"de", u"du", u"la", u"le", u"les", u"pour", u"avec", u"au", u"aux", u"\u00e0", u"y",
        u"e", u"o", u"u", u"del", u"el", u"los", u"las", u"para", u"con", u"en", u"di", u"da", u"della",
        u"dei", u"delle", u"per", u"dos",
        // Dutch and Nordic
        u"van", u"voor", u"met", u"het", u"og", u"och", u"eller", u"til", u"av", u"af", u"f\u00f6r", u"ja", u"tai",
        // Polish and Turkish
        u"i", u"oraz", u"lub", u"dla", u"z", u"w", u"ve", u"veya", u"ile",
        // Russian and Ukrainian
        u"\u0438", u"\u0438\u043b\u0438", u"\u0434\u043b\u044f", u"\u0432", u"\u0441", u"\u043d\u0430",
        u"\u043e\u0442", u"\u0456", u"\u0439", u"\u0442\u0430", u"\u0430\u0431\u043e",
        // Hindi
        u"\u0914\u0930", u"\u092f\u093e", u"\u0915\u093e", u"\u0915\u0947", u"\u0915\u0940", u"\u092e\u0947\u0902"};
    const QString original = QString::fromUcs4(word.data(), static_cast<qsizetype>(word.size()));
    const QString lowered = original.toLower();
    // One-letter connectors match only in lowercase, so "Vitamin E" keeps its letter.
    if (original.size() == 1 && original != lowered) return false;
    return std::any_of(std::begin(kConnectors), std::end(kConnectors), [&lowered](std::u16string_view entry) {
        return lowered == QStringView(entry.data(), static_cast<qsizetype>(entry.size()));
    });
}

void drop_trailing_connector(std::u32string& text)
{
    const auto words = word_spans(text);
    if (words.size() < 2 || words.back().second != text.size()) return;
    const auto [begin, end] = words.back();
    if (is_connector(text.substr(begin, end - begin))) text.resize(begin);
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
        drop_trailing_connector(text);
    }
    return QString::fromUcs4(text.data(), static_cast<qsizetype>(text.size())).toUtf8().toStdString();
}
