#ifndef CUSTOMAPIDIALOG_HPP
#define CUSTOMAPIDIALOG_HPP

#include "Types.hpp"

#include <QCoreApplication>
#include <QDialog>
#include <QString>

#include <array>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTextEdit;

/**
 * @brief Dialog for creating or editing custom OpenAI-compatible API entries.
 */
class CustomApiDialog : public QDialog
{
    Q_DECLARE_TR_FUNCTIONS(CustomApiDialog)
public:
    /**
     * @brief Construct a dialog for a new custom API entry.
     * @param parent Parent widget.
     */
    explicit CustomApiDialog(QWidget* parent = nullptr);
    /**
     * @brief Construct a dialog pre-populated with an existing entry.
     * @param parent Parent widget.
     * @param existing Existing custom API values to edit.
     */
    explicit CustomApiDialog(QWidget* parent, const CustomApiEndpoint& existing);

    /**
     * @brief Return the dialog values as a CustomApiEndpoint entry.
     */
    CustomApiEndpoint result() const;

private:
    /**
     * @brief Build the dialog layout and widgets.
     */
    void setup_ui();
    /**
     * @brief Connect widget signals to validation and handlers.
     */
    void wire_signals();
    /**
     * @brief Explain image uploads when the user enables vision support.
     * @return True when OK is chosen, false when the setting should remain disabled.
     */
    bool confirm_image_upload();
    /**
     * @brief Apply existing values to the input fields.
     * @param existing Existing custom API values to load.
     */
    void apply_existing(const CustomApiEndpoint& existing);
    /**
     * @brief Validate inputs and update the ok button state.
     */
    void validate_inputs();
    /**
     * @brief Unlock the group thinking levels for Custom; otherwise let them show the general level.
     */
    void update_thinking_groups();
    /**
     * @brief Enable the thinking budget while any kind of request still thinks.
     */
    void update_thinking_budget_enabled();

    QLineEdit* name_edit{nullptr};
    QTextEdit* description_edit{nullptr};
    QLineEdit* base_url_edit{nullptr};
    QLineEdit* model_edit{nullptr};
    QLineEdit* api_key_edit{nullptr};
    QCheckBox* show_api_key_checkbox{nullptr};
    QComboBox* thinking_level_combo{nullptr};
    QComboBox* thinking_read_content_combo{nullptr};
    QComboBox* thinking_name_combo{nullptr};
    QComboBox* thinking_choose_folder_combo{nullptr};
    /** Group levels in combo order, kept while a general level is shown instead. */
    std::array<QString, 3> thinking_group_levels;
    bool thinking_groups_set{false};
    QSpinBox* thinking_budget_spin{nullptr};
    QSpinBox* request_timeout_spin{nullptr};
    QCheckBox* image_analysis_checkbox{nullptr};
    QPushButton* ok_button{nullptr};
};

#endif // CUSTOMAPIDIALOG_HPP
