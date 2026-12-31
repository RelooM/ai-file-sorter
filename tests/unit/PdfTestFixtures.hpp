/**
 * @file PdfTestFixtures.hpp
 * @brief Generates small PDF files with and without embedded text for tests.
 */
#pragma once

#include "Utils.hpp"

#include <QImage>
#include <QMarginsF>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace PdfTestFixtures {

/** Height of the source scan; the bars below are positioned relative to it. */
inline constexpr int kScanHeight = 1754;
/** Vertical centre of the first black bar in the source scan. */
inline constexpr int kFirstBarCentre = 230;

/**
 * @brief Write an image-only A4 PDF, like the output of a scanner. Needs a QtAppContext.
 * @param path Destination file.
 * @param pages Number of identical pages.
 * @param blank Leave the pages white instead of drawing black bars.
 */
inline void write_scanned_pdf(const std::filesystem::path& path, int pages, bool blank = false)
{
    QImage scan(1240, kScanHeight, QImage::Format_RGB32);
    scan.fill(Qt::white);
    if (!blank) {
        QPainter bars(&scan);
        for (int top = 200; top < 1400; top += 200) {
            bars.fillRect(150, top, 940, 60, Qt::black);
        }
    }
    QPdfWriter writer(QString::fromStdString(Utils::path_to_utf8(path)));
    writer.setPageSize(QPageSize(QPageSize::A4));
    writer.setPageMargins(QMarginsF(0, 0, 0, 0));
    QPainter painter(&writer);
    if (!painter.isActive()) {
        throw std::runtime_error("Cannot write test PDF.");
    }
    for (int page = 0; page < pages; ++page) {
        if (page > 0) writer.newPage();
        painter.drawImage(painter.viewport(), scan);
    }
}

/**
 * @brief Write a one-page PDF with embedded Helvetica text.
 * @param path Destination file.
 * @param text ASCII text without parentheses or backslashes.
 */
inline void write_text_pdf(const std::filesystem::path& path, const std::string& text)
{
    const std::string stream = "BT /F1 12 Tf 72 720 Td (" + text + ") Tj ET";
    const std::vector<std::string> objects{
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
        "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        "<< /Length " + std::to_string(stream.size()) + " >>\nstream\n" + stream + "\nendstream"};
    std::string pdf = "%PDF-1.4\n";
    std::string xref = "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
    for (std::size_t index = 0; index < objects.size(); ++index) {
        const auto offset = std::to_string(pdf.size());
        xref += std::string(10 - offset.size(), '0') + offset + " 00000 n \n";
        pdf += std::to_string(index + 1) + " 0 obj\n" + objects[index] + "\nendobj\n";
    }
    const auto xref_offset = pdf.size();
    pdf += xref + "trailer\n<< /Size " + std::to_string(objects.size() + 1) +
        " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref_offset) + "\n%%EOF\n";
    std::ofstream(path, std::ios::binary) << pdf;
}

} // namespace PdfTestFixtures
