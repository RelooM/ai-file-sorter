#ifndef LLMCLIENT_HPP
#define LLMCLIENT_HPP

#include "ILLMClient.hpp"
#include "ChatCompletionTransport.hpp"
#include <Types.hpp>
#include <string>

class LLMClient : public ILLMClient {
public:
    /**
     * @brief Create an OpenAI-compatible client, optionally targeting a custom base URL.
     */
    LLMClient(std::string api_key, std::string model, std::string base_url = std::string());
    /**
     * @brief Create a client for a saved custom connection, applying its thinking settings and timeout.
     * @param endpoint Custom API connection with base URL and model id.
     */
    explicit LLMClient(const CustomApiEndpoint& endpoint);
    ~LLMClient() override;
    std::string categorize_file(const std::string& file_name,
                                const std::string& file_path,
                                FileType file_type,
                                const std::string& consistency_context) override;
    std::string complete_prompt(const std::string& prompt,
                                int max_tokens) override;
    /** @brief Same request as complete_prompt, at the level for reading content. */
    std::string complete_document_prompt(const std::string& prompt, int max_tokens) override;
    /** @brief Same request as categorize_file, at the level for choosing folders; the constraint is unused. */
    std::string categorize_file_constrained(const std::string& file_name,
                                            const std::string& file_path,
                                            FileType file_type,
                                            const std::string& consistency_context,
                                            const LLMResponseConstraint& constraint) override;
    std::optional<std::chrono::milliseconds> configured_request_timeout() const override;
    void set_prompt_logging_enabled(bool enabled) override;

private:
#ifdef AI_FILE_SORTER_TEST_BUILD
    friend struct APICompletionTestAccess;
#endif
    ChatCompletionTransport transport_;
    std::string send_api_request(std::string json_payload);
    std::string request_category(const std::string& file_name,
                                 const std::string& file_path,
                                 FileType file_type,
                                 const std::string& consistency_context,
                                 ThinkingGroup group);
    std::string request_completion(const std::string& prompt, int max_tokens, ThinkingGroup group);
    std::string make_payload(const std::string &file_name,
                             const std::string &file_path,
                                const FileType file_type,
                                const std::string& consistency_context,
                                ThinkingGroup group = ThinkingGroup::Name);
    std::string make_completion_payload(
                                     const std::string& user_prompt,
                                     int max_tokens,
                                     ThinkingGroup group = ThinkingGroup::Name) const;
    std::string effective_model() const;
    bool prompt_logging_enabled{false};
    std::string last_prompt;
    std::string model;
    /** @brief Saved custom connection; empty for OpenAI, which gets no thinking settings or timeout. */
    CustomApiEndpoint connection_;
};

#endif
