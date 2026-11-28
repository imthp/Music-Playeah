#include "platform/exclusive_output.hpp"

namespace mp::app::platform {

std::unique_ptr<core::audio::OutputBackend> createExclusiveOutput() { return nullptr; }
bool exclusiveOutputAvailable() { return false; }

}  // namespace mp::app::platform
