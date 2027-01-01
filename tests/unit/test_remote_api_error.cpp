#include <catch2/catch_test_macros.hpp>

#include "LLMErrors.hpp"
#include "RemoteApiError.hpp"

#include <stdexcept>
#include <string>

TEST_CASE("RemoteApiError parses numeric Retry-After headers")
{
    REQUIRE(RemoteApiError::parse_retry_after_seconds(" 20\r\n").value() == 20);
    REQUIRE(RemoteApiError::parse_retry_after_seconds("1.2").value() == 2);
    REQUIRE_FALSE(RemoteApiError::parse_retry_after_seconds("Wed, 21 Oct 2015 07:28:00 GMT").has_value());
}

TEST_CASE("RemoteApiError turns non-JSON 429 responses into BackoffError")
{
    try {
        RemoteApiError::throw_for_http_error("OpenRouter",
                                             429,
                                             "Too many requests",
                                             "17",
                                             nullptr);
        FAIL("Expected BackoffError");
    } catch (const BackoffError& ex) {
        REQUIRE(ex.retry_after_seconds() == 17);
        REQUIRE(std::string(ex.what()).find("rate limit") != std::string::npos);
        REQUIRE(std::string(ex.what()).find("Too many requests") != std::string::npos);
    }
}

TEST_CASE("RemoteApiError extracts Gemini quota retry delays from JSON")
{
    const std::string payload =
        R"({"error":{"code":429,"status":"RESOURCE_EXHAUSTED","message":"Quota exceeded. Please retry in 2.4s"}})";

    try {
        RemoteApiError::throw_for_http_error("Gemini", 429, payload, "", nullptr);
        FAIL("Expected BackoffError");
    } catch (const BackoffError& ex) {
        REQUIRE(ex.retry_after_seconds() == 3);
        REQUIRE(std::string(ex.what()).find("RESOURCE_EXHAUSTED") != std::string::npos);
    }
}

TEST_CASE("RemoteApiError reports non-JSON server errors without JSON parse failures")
{
    try {
        RemoteApiError::throw_for_http_error("Remote LLM",
                                             503,
                                             "<html>temporary outage</html>",
                                             "",
                                             nullptr);
        FAIL("Expected runtime_error");
    } catch (const BackoffError&) {
        FAIL("Expected non-retryable runtime_error");
    } catch (const std::runtime_error& ex) {
        const std::string message = ex.what();
        REQUIRE(message.find("Server Error") != std::string::npos);
        REQUIRE(message.find("HTTP 503") != std::string::npos);
        REQUIRE(message.find("temporary outage") != std::string::npos);
        REQUIRE(message.find("parse JSON") == std::string::npos);
    }
}

TEST_CASE("Remote API context limits request document chunking without masking other errors", "[document-budget]")
{
    for (const auto* payload : {
        R"({"error":{"code":"context_length_exceeded","message":"Input is too long"}})",
        R"({"error":{"status":"INVALID_ARGUMENT","message":"The input token count exceeds the maximum number of tokens allowed"}})",
        R"({"error":{"message":"This model has a maximum context length of 2048 tokens"}})"
    }) {
        CHECK_THROWS_AS(RemoteApiError::throw_for_http_error("Provider", 400, payload, "", nullptr), PromptBudgetError);
    }
    CHECK_THROWS_AS(RemoteApiError::throw_for_http_error("Provider", 413, "Payload too large", "", nullptr), PromptBudgetError);
    try {
        RemoteApiError::throw_for_http_error("Provider", 400, R"({"error":{"message":"Unknown model"}})", "", nullptr);
        FAIL("Expected a provider error");
    } catch (const PromptBudgetError&) {
        FAIL("An unrelated error must not trigger chunking");
    } catch (const std::runtime_error&) {}
    CHECK_THROWS_AS(RemoteApiError::throw_for_http_error("Provider", 429,
        R"({"error":{"message":"Input token count exceeds per-minute quota"}})", "", nullptr), BackoffError);
}

TEST_CASE("llama.cpp server context overflow asks for a smaller request", "[document-budget][folders-per-request]")
{
    for (const auto* payload : {
        R"({"error":{"code":400,"message":"request (9000 tokens) exceeds the available context size (8192 tokens), try increasing it","type":"exceed_context_size_error","n_prompt_tokens":9000,"n_ctx":8192}})",
        R"({"error":{"code":400,"message":"input (9000 tokens) is larger than the max context size (8192 tokens). skipping","type":"exceed_context_size_error","n_prompt_tokens":9000,"n_ctx":8192}})",
        R"({"error":{"message":"The request exceeds the available context size, try increasing it"}})"
    }) {
        CAPTURE(payload);
        CHECK_THROWS_AS(RemoteApiError::throw_for_http_error("Provider", 400, payload, "", nullptr), PromptBudgetError);
    }
    CHECK_THROWS_AS(RemoteApiError::throw_for_http_error("Provider", 400,
        R"({"error":{"code":400,"message":"Bad request","type":"invalid_request_error"}})", "", nullptr),
        RejectedRequestError);
}

TEST_CASE("RemoteApiError separates refused requests from temporary failures", "[scanned-pdf]")
{
    const auto rejected = [](long status, const char* payload) {
        try {
            RemoteApiError::throw_for_http_error("Provider", status, payload, "", nullptr);
        } catch (const RejectedRequestError&) {
            return true;
        } catch (const std::runtime_error&) {}
        return false;
    };
    for (const long status : {400, 401, 403, 415, 422}) {
        CAPTURE(status);
        CHECK(rejected(status, R"({"error":{"message":"Not supported"}})"));
    }
    for (const long status : {402, 404, 408, 429, 500, 502, 503}) {
        CAPTURE(status);
        CHECK_FALSE(rejected(status, R"({"error":{"message":"Try again"}})"));
    }
    CHECK(rejected(500, R"({"error":{"message":"the reply reached max tokens while still thinking"}})"));
}
