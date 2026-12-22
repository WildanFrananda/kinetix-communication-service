#pragma once

#include "domain/Message.hpp"

namespace communication::app {

struct SentMessage {
    domain::Message message;
    bool broadcast;
    bool duplicate;
};

}  // namespace communication::app
