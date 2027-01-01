#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include "TestHelpers.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace {

/**
 * @brief Points the app's profile folders at a temporary one for the whole run.
 *
 * Tests still isolate themselves; this keeps one that forgets away from the user's real files.
 */
class ProfileIsolation : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(Catch::TestRunInfo const&) override
    {
        root_.emplace();
        const auto profile = root_->path() / "isolated-profile";
        std::filesystem::create_directories(profile);
        for (const char* name : {"AI_FILE_SORTER_CONFIG_DIR", "APPDATA", "LOCALAPPDATA"}) {
            guards_.push_back(std::make_unique<EnvVarGuard>(name, Utils::path_to_utf8(profile)));
        }
    }

    void testRunEnded(Catch::TestRunStats const&) override
    {
        guards_.clear();
        root_.reset();
    }

private:
    std::optional<TempDir> root_;
    std::vector<std::unique_ptr<EnvVarGuard>> guards_;
};

} // namespace

CATCH_REGISTER_LISTENER(ProfileIsolation)

TEST_CASE("A test run starts away from the real user profile", "[profile-isolation]")
{
    for (const char* name : {"AI_FILE_SORTER_CONFIG_DIR", "APPDATA", "LOCALAPPDATA"}) {
        CAPTURE(name);
        const auto value = Utils::getenv_utf8(name);
        REQUIRE(value);
        CHECK(Utils::utf8_to_path(*value).filename() == "isolated-profile");
    }
}
