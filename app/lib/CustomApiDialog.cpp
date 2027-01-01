#include "CustomApiDialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTextEdit>
#include <QVBoxLayout>

#include <algorithm>

CustomApiDialog::CustomApiDialog(QWidget* parent)
    : QDialog(parent)
{
    setup_ui();
    wire_signals();
}

CustomApiDialog::CustomApiDialog(QWidget* parent, const CustomApiEndpoint& existing)
    : QDialog(parent)
{
    setup_ui();
    wire_signals();
    apply_existing(existing);
}

void CustomApiDialog::setup_ui()
{
    setWindowTitle(tr("Custom OpenAI-compatible API"));
    auto* layout = new QVBoxLayout(this);

    auto* form = new QFormLayout();
    name_edit = new QLineEdit(this);
    description_edit = new QTextEdit(this);
    description_edit->setFixedHeight(70);

    base_url_edit = new QLineEdit(this);
    base_url_edit->setPlaceholderText(tr("e.g. http://localhost:1234/v1"));

    model_edit = new QLineEdit(this);
    model_edit->setPlaceholderText(tr("e.g. llama-3.1, gpt-4o-mini"));

    api_key_edit = new QLineEdit(this);
    api_key_edit->setEchoMode(QLineEdit::Password);
    api_key_edit->setClearButtonEnabled(true);
    show_api_key_checkbox = new QCheckBox(tr("Show"), this);
    auto* api_key_row = new QWidget(this);
    auto* api_key_layout = new QHBoxLayout(api_key_row);
    api_key_layout->setContentsMargins(0, 0, 0, 0);
    api_key_layout->addWidget(api_key_edit, 1);
    api_key_layout->addWidget(show_api_key_checkbox);

    form->addRow(tr("Display name"), name_edit);
    form->addRow(tr("Description"), description_edit);
    form->addRow(tr("Base URL or endpoint"), base_url_edit);
    form->addRow(tr("Model"), model_edit);
    form->addRow(tr("API key (optional)"), api_key_row);
    thinking_level_combo = new QComboBox(this);
    thinking_level_combo->setObjectName(QStringLiteral("apiThinkingLevel"));
    thinking_level_combo->addItem(tr("Default"), QString());
    thinking_level_combo->addItem(tr("Off"), QStringLiteral("none"));
    thinking_level_combo->addItem(tr("Low"), QStringLiteral("low"));
    thinking_level_combo->addItem(tr("Medium"), QStringLiteral("medium"));
    thinking_level_combo->addItem(tr("High"), QStringLiteral("high"));
    thinking_level_combo->addItem(tr("Custom"), QStringLiteral("custom"));
    thinking_level_combo->setToolTip(tr("Sent as reasoning_effort. Off turns thinking off. With Low, Medium or High, set a thinking budget so thinking leaves room for the answer. Leave at Default if the server does not support it."));
    form->addRow(tr("Thinking level"), thinking_level_combo);
    const auto add_group = [&](const char* object_name, const QString& label, const QString& tool_tip) {
        auto* combo = new QComboBox(this);
        combo->setObjectName(QLatin1String(object_name));
        combo->addItem(tr("Default"), QString());
        combo->addItem(tr("Off"), QStringLiteral("none"));
        combo->addItem(tr("Low"), QStringLiteral("low"));
        combo->addItem(tr("Medium"), QStringLiteral("medium"));
        combo->addItem(tr("High"), QStringLiteral("high"));
        combo->setToolTip(tool_tip);
        form->addRow(label, combo);
        return combo;
    };
    thinking_read_content_combo = add_group("apiThinkingReadContent", tr("Thinking: read content"),
        tr("Used for document summaries, including their suggested filenames, image descriptions and scanned pages."));
    thinking_name_combo = add_group("apiThinkingName", tr("Thinking: name"),
        tr("Used for categories, translations and image filenames."));
    thinking_choose_folder_combo = add_group("apiThinkingChooseFolder", tr("Thinking: choose folder"),
        tr("Used to compare existing folders and suggest new ones when sorting into an existing folder structure."));
    thinking_budget_spin = new QSpinBox(this);
    thinking_budget_spin->setObjectName(QStringLiteral("apiThinkingBudget"));
    thinking_budget_spin->setRange(0, kMaxThinkingBudgetTokens);
    thinking_budget_spin->setSingleStep(1024);
    thinking_budget_spin->setSpecialValueText(tr("Off"));
    thinking_budget_spin->setToolTip(tr("For thinking models. Limits thinking and reserves separate room for the answer. Leave off if the server does not support reasoning_budget_tokens."));
    form->addRow(tr("Thinking budget (tokens)"), thinking_budget_spin);
    request_timeout_spin = new QSpinBox(this);
    request_timeout_spin->setObjectName(QStringLiteral("apiRequestTimeout"));
    request_timeout_spin->setRange(0, kMaxApiRequestTimeoutSeconds);
    request_timeout_spin->setSingleStep(30);
    request_timeout_spin->setSpecialValueText(tr("Default"));
    request_timeout_spin->setToolTip(tr("How long to wait for each reply. Increase this when using a large thinking budget."));
    form->addRow(tr("Request timeout (seconds)"), request_timeout_spin);
    image_analysis_checkbox = new QCheckBox(tr("Vision-capable model"), this);
    image_analysis_checkbox->setObjectName(QStringLiteral("apiVisionCapability"));
    image_analysis_checkbox->setToolTip(tr("Makes this connection available in the visual model selector. Image contents are sent to the selected server."));
    form->addRow(QString(), image_analysis_checkbox);

    layout->addLayout(form);
    update_thinking_groups();

    auto* hint = new QLabel(tr("Enter a base URL (e.g. http://localhost:1234/v1) or a full /chat/completions endpoint."), this);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto* button_box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    ok_button = button_box->button(QDialogButtonBox::Ok);
    ok_button->setEnabled(false);
    layout->addWidget(button_box);

    connect(button_box, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(button_box, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void CustomApiDialog::wire_signals()
{
    connect(name_edit, &QLineEdit::textChanged, this, &CustomApiDialog::validate_inputs);
    connect(base_url_edit, &QLineEdit::textChanged, this, &CustomApiDialog::validate_inputs);
    connect(model_edit, &QLineEdit::textChanged, this, &CustomApiDialog::validate_inputs);
    connect(thinking_level_combo, &QComboBox::currentIndexChanged, this, [this]() {
        update_thinking_groups();
        update_thinking_budget_enabled();
    });
    const std::array groups{thinking_read_content_combo, thinking_name_combo, thinking_choose_folder_combo};
    for (std::size_t i = 0; i < groups.size(); ++i) {
        connect(groups[i], &QComboBox::currentIndexChanged, this, [this, i, combo = groups[i]]() {
            if (thinking_level_combo->currentData().toString() == QStringLiteral("custom")) {
                thinking_group_levels[i] = combo->currentData().toString();
                update_thinking_budget_enabled();
            }
        });
    }
    connect(image_analysis_checkbox, &QCheckBox::clicked, this, [this](bool checked) {
        if (checked && !confirm_image_upload()) {
            image_analysis_checkbox->setChecked(false);
        }
    });
    if (show_api_key_checkbox) {
        connect(show_api_key_checkbox, &QCheckBox::toggled, this, [this](bool checked) {
            if (api_key_edit) {
                api_key_edit->setEchoMode(checked ? QLineEdit::Normal : QLineEdit::Password);
            }
        });
    }
}

bool CustomApiDialog::confirm_image_upload()
{
    QMessageBox box(this);
    box.setObjectName(QStringLiteral("imageUploadConfirmation"));
    box.setIcon(QMessageBox::Information);
    box.setWindowTitle(tr("Send images to server?"));
    box.setText(tr("When this connection is selected for image analysis, the scanned images will be sent to the configured API server for processing.\n\nClick OK to enable this setting or Cancel to leave it disabled."));
    box.setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
    box.setDefaultButton(QMessageBox::Cancel);
    box.setEscapeButton(QMessageBox::Cancel);
    return box.exec() == QMessageBox::Ok;
}

void CustomApiDialog::apply_existing(const CustomApiEndpoint& existing)
{
    name_edit->setText(QString::fromStdString(existing.name));
    description_edit->setPlainText(QString::fromStdString(existing.description));
    base_url_edit->setText(QString::fromStdString(existing.base_url));
    model_edit->setText(QString::fromStdString(existing.model));
    api_key_edit->setText(QString::fromStdString(existing.api_key));
    image_analysis_checkbox->setChecked(existing.image_analysis_enabled);
    const auto select_level = [](QComboBox* combo, const std::string& level) {
        combo->setCurrentIndex(std::max(0, combo->findData(QString::fromStdString(level))));
    };
    thinking_groups_set = existing.thinking_groups_set || existing.thinking_level == "custom";
    thinking_group_levels = {QString::fromStdString(existing.thinking_level_read_content),
                             QString::fromStdString(existing.thinking_level_name),
                             QString::fromStdString(existing.thinking_level_choose_folder)};
    select_level(thinking_level_combo, existing.thinking_level);
    update_thinking_groups();
    update_thinking_budget_enabled();
    thinking_budget_spin->setValue(existing.thinking_budget_tokens);
    request_timeout_spin->setValue(existing.request_timeout_seconds);
    validate_inputs();
}

void CustomApiDialog::validate_inputs()
{
    const bool valid = !name_edit->text().trimmed().isEmpty()
        && !base_url_edit->text().trimmed().isEmpty()
        && !model_edit->text().trimmed().isEmpty();
    if (ok_button) {
        ok_button->setEnabled(valid);
    }
}

void CustomApiDialog::update_thinking_groups()
{
    const QString general = thinking_level_combo->currentData().toString();
    const bool custom = general == QStringLiteral("custom");
    const std::array groups{thinking_read_content_combo, thinking_name_combo, thinking_choose_folder_combo};
    if (custom && !thinking_groups_set) {
        // The first Custom starts with the general level the boxes are still showing.
        for (std::size_t i = 0; i < groups.size(); ++i) {
            thinking_group_levels[i] = groups[i]->currentData().toString();
        }
        thinking_groups_set = true;
    }
    for (std::size_t i = 0; i < groups.size(); ++i) {
        const QString level = custom ? thinking_group_levels[i] : general;
        groups[i]->setEnabled(custom);
        groups[i]->setCurrentIndex(std::max(0, groups[i]->findData(level)));
    }
}

void CustomApiDialog::update_thinking_budget_enabled()
{
    const CustomApiEndpoint current = result();
    const auto thinks = [&](ThinkingGroup group) { return thinking_for(current, group).level != "none"; };
    thinking_budget_spin->setEnabled(thinks(ThinkingGroup::ReadContent) || thinks(ThinkingGroup::Name) ||
                                     thinks(ThinkingGroup::ChooseFolder));
}

CustomApiEndpoint CustomApiDialog::result() const
{
    CustomApiEndpoint endpoint;
    endpoint.name = name_edit->text().trimmed().toStdString();
    endpoint.description = description_edit->toPlainText().trimmed().toStdString();
    endpoint.base_url = base_url_edit->text().trimmed().toStdString();
    endpoint.model = model_edit->text().trimmed().toStdString();
    endpoint.api_key = api_key_edit->text().trimmed().toStdString();
    endpoint.image_analysis_enabled = image_analysis_checkbox->isChecked();
    endpoint.thinking_level = thinking_level_combo->currentData().toString().toStdString();
    endpoint.thinking_level_read_content = thinking_group_levels[0].toStdString();
    endpoint.thinking_level_name = thinking_group_levels[1].toStdString();
    endpoint.thinking_level_choose_folder = thinking_group_levels[2].toStdString();
    endpoint.thinking_groups_set = thinking_groups_set;
    endpoint.thinking_budget_tokens = thinking_budget_spin->value();
    endpoint.request_timeout_seconds = request_timeout_spin->value();
    return endpoint;
}
