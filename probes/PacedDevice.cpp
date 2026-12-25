#include "PacedDevice.h"

// Stubs: the acceptance tests of #167 come before the code.
struct PacedDevice::State
{
};

PacedDevice::PacedDevice(PacedDeviceOptions, Callback) : state(std::make_unique<State>())
{
}

PacedDevice::~PacedDevice() = default;

bool PacedDevice::audioPriorityActive() const noexcept
{
    return false;
}
