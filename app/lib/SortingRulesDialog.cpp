#include "SortingRulesDialog.hpp"

#include "Settings.hpp"

#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

namespace {
constexpr int kDialogWidth = 650;
constexpr int kDialogHeight = 640;
constexpr int kMinimumDialogWidth = 440;
constexpr int kScanLimitStep = 500;
constexpr int kPerRequestStep = 64;

QSlider* make_word_slider(QWidget* parent, const QString& name, int value, int minimum, int maximum)
{
    auto* slider = new QSlider(Qt::Horizontal, parent);
    slider->setObjectName(name);
    slider->setRange(minimum, maximum);
    slider->setSingleStep(1);
    slider->setPageStep(1);
    slider->setTickInterval(1);
    slider->setTickPosition(QSlider::TicksBelow);
    slider->setValue(value);
    return slider;
}

QWidget* make_slider_row(QSlider* slider, QLabel* value, QWidget* parent)
{
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    value->setMinimumWidth(value->fontMetrics().horizontalAdvance(QStringLiteral("6 words")));
    layout->addWidget(slider, 1);
    layout->addWidget(value);
    return row;
}
}

SortingRulesDialog::SortingRulesDialog(Settings& settings, QWidget* parent)
    : QDialog(parent), settings_(settings)
{
    setObjectName(QStringLiteral("sortingRulesDialog"));
    resize(kDialogWidth, kDialogHeight);
    setMinimumWidth(kMinimumDialogWidth);

    auto* layout = new QVBoxLayout(this);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* content_layout = new QVBoxLayout(content);
    rules_widget_ = new QWidget(content);
    content_layout->addWidget(rules_widget_);

    filename_group_ = new QGroupBox(content);
    auto* form = new QFormLayout(filename_group_);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    image_label_ = new QLabel(filename_group_);
    document_label_ = new QLabel(filename_group_);
    image_value_ = new QLabel(filename_group_);
    document_value_ = new QLabel(filename_group_);
    image_slider_ = make_word_slider(filename_group_, QStringLiteral("imageFilenameWordsSlider"),
                                     settings.get_image_filename_words(),
                                     kMinimumFilenameWords, kMaximumFilenameWords);
    document_slider_ = make_word_slider(filename_group_, QStringLiteral("documentFilenameWordsSlider"),
                                        settings.get_document_filename_words(),
                                        kMinimumFilenameWords, kMaximumFilenameWords);
    image_label_->setBuddy(image_slider_);
    document_label_->setBuddy(document_slider_);
    form->addRow(image_label_, make_slider_row(image_slider_, image_value_, filename_group_));
    form->addRow(document_label_, make_slider_row(document_slider_, document_value_, filename_group_));
    content_layout->addWidget(filename_group_);

    folder_group_ = new QGroupBox(content);
    auto* folder_form = new QFormLayout(folder_group_);
    folder_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    folder_label_ = new QLabel(folder_group_);
    subfolder_label_ = new QLabel(folder_group_);
    folder_value_ = new QLabel(folder_group_);
    subfolder_value_ = new QLabel(folder_group_);
    folder_slider_ = make_word_slider(folder_group_, QStringLiteral("folderWordsSlider"),
                                      settings.get_folder_words(), kNoFolderWordLimit, kMaximumFolderWords);
    subfolder_slider_ = make_word_slider(folder_group_, QStringLiteral("subfolderWordsSlider"),
                                         settings.get_subfolder_words(), kNoFolderWordLimit, kMaximumFolderWords);
    folder_label_->setBuddy(folder_slider_);
    subfolder_label_->setBuddy(subfolder_slider_);
    folder_form->addRow(folder_label_, make_slider_row(folder_slider_, folder_value_, folder_group_));
    folder_form->addRow(subfolder_label_, make_slider_row(subfolder_slider_, subfolder_value_, folder_group_));
    content_layout->addWidget(folder_group_);

    auto* scan_form = new QFormLayout();
    scan_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    scan_limit_label_ = new QLabel(content);
    scan_limit_spin_ = new QSpinBox(content);
    scan_limit_spin_->setObjectName(QStringLiteral("maxScannedFoldersSpinBox"));
    scan_limit_spin_->setRange(kMinimumScannedFolders, kMaximumScannedFolders);
    scan_limit_spin_->setSingleStep(kScanLimitStep);
    scan_limit_spin_->setValue(settings.get_max_scanned_folders());
    scan_limit_label_->setBuddy(scan_limit_spin_);
    scan_form->addRow(scan_limit_label_, scan_limit_spin_);
    per_request_label_ = new QLabel(content);
    per_request_spin_ = new QSpinBox(content);
    per_request_spin_->setObjectName(QStringLiteral("foldersPerRequestSpinBox"));
    per_request_spin_->setRange(kMinimumFoldersPerRequest, kMaximumFoldersPerRequest);
    per_request_spin_->setSingleStep(kPerRequestStep);
    per_request_spin_->setValue(settings.get_folders_per_request());
    per_request_label_->setBuddy(per_request_spin_);
    scan_form->addRow(per_request_label_, per_request_spin_);
    content_layout->addLayout(scan_form);
    content_layout->addStretch();
    scroll->setWidget(content);
    layout->addWidget(scroll);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(image_slider_, &QSlider::valueChanged, this, [this, &settings](int words) {
        settings.set_image_filename_words(words);
        retranslate();
    });
    connect(document_slider_, &QSlider::valueChanged, this, [this, &settings](int words) {
        settings.set_document_filename_words(words);
        retranslate();
    });
    connect(folder_slider_, &QSlider::valueChanged, this, [this, &settings](int words) {
        settings.set_folder_words(words);
        retranslate();
    });
    connect(subfolder_slider_, &QSlider::valueChanged, this, [this, &settings](int words) {
        settings.set_subfolder_words(words);
        retranslate();
    });
    connect(scan_limit_spin_, &QSpinBox::valueChanged, this, [&settings](int folders) {
        settings.set_max_scanned_folders(folders);
    });
    connect(per_request_spin_, &QSpinBox::valueChanged, this, [&settings](int folders) {
        settings.set_folders_per_request(folders);
    });
    retranslate();
}

QWidget* SortingRulesDialog::rules_widget() const
{
    return rules_widget_;
}

void SortingRulesDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslate();
    }
}

void SortingRulesDialog::showEvent(QShowEvent* event)
{
    const QSignalBlocker image_blocker(image_slider_);
    const QSignalBlocker document_blocker(document_slider_);
    const QSignalBlocker folder_blocker(folder_slider_);
    const QSignalBlocker subfolder_blocker(subfolder_slider_);
    const QSignalBlocker scan_limit_blocker(scan_limit_spin_);
    const QSignalBlocker per_request_blocker(per_request_spin_);
    image_slider_->setValue(settings_.get_image_filename_words());
    document_slider_->setValue(settings_.get_document_filename_words());
    folder_slider_->setValue(settings_.get_folder_words());
    subfolder_slider_->setValue(settings_.get_subfolder_words());
    scan_limit_spin_->setValue(settings_.get_max_scanned_folders());
    per_request_spin_->setValue(settings_.get_folders_per_request());
    retranslate();
    QDialog::showEvent(event);
}

void SortingRulesDialog::retranslate()
{
    setWindowTitle(tr("Sorting Rules"));
    filename_group_->setTitle(tr("Maximum filename words"));
    image_label_->setText(tr("Images"));
    document_label_->setText(tr("Documents"));
    image_value_->setText(tr("%1 words").arg(image_slider_->value()));
    document_value_->setText(tr("%1 words").arg(document_slider_->value()));
    image_slider_->setToolTip(tr("Set the maximum number of descriptive words in suggested picture filenames (3 to 6). Added dates and other details may make the full name longer."));
    document_slider_->setToolTip(tr("Set the maximum number of descriptive words in suggested document filenames (3 to 6). Added dates and other details may make the full name longer."));
    image_slider_->setAccessibleName(tr("Image filename word limit"));
    document_slider_->setAccessibleName(tr("Document filename word limit"));

    const auto limit_text = [](int words) {
        if (words == kNoFolderWordLimit) return tr("No limit");
        return words == 1 ? tr("1 word") : tr("%1 words").arg(words);
    };
    folder_group_->setTitle(tr("Maximum folder name words"));
    folder_label_->setText(tr("Folders"));
    subfolder_label_->setText(tr("Subfolders"));
    folder_value_->setText(limit_text(folder_slider_->value()));
    subfolder_value_->setText(limit_text(subfolder_slider_->value()));
    const QString folder_tooltip = tr("Set the maximum number of words in new folder names. Existing folders, built-in main categories, names from your category lists and saved names stay unchanged. Numbers, words with digits and added dates do not count.");
    folder_slider_->setToolTip(folder_tooltip);
    subfolder_slider_->setToolTip(folder_tooltip);
    folder_slider_->setAccessibleName(tr("Folder name word limit"));
    subfolder_slider_->setAccessibleName(tr("Subfolder name word limit"));
    scan_limit_label_->setText(tr("Maximum folders to read"));
    scan_limit_spin_->setToolTip(tr("Applies to \"Use existing folder structure\" sorting. Folders beyond this limit are ignored, starting with the deepest ones. Higher values make each new file slower."));
    per_request_label_->setText(tr("Folders per request"));
    per_request_spin_->setToolTip(tr("Applies to \"Use existing folder structure\" sorting. How many existing folders the model compares in one request. Higher values mean fewer requests per file but longer prompts, need a model with enough context and may make the choice less accurate."));
}
