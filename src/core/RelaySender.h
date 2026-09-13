#pragma once

// The one sender a relay plug has for sequence control.
//
// This is StateSender<bool>: the generic sender instantiated for an ON/OFF
// state. The full documentation is in StateSender.h.

#include "StateSender.h"

namespace tplink {

using RelaySender = StateSender<bool>;

}  // namespace tplink
