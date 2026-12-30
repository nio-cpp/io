#pragma once

#include <kelcoro/gate.hpp>

namespace nio::io
{

// Each user of a resource holds the gate; co_await close() refuses new holders and waits for the current ones
using gate = dd::gate;

}
