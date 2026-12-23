#include "MasterTrigger.h"

using STI::Engine::MasterTrigger;
using STI::Device::DeviceID;


MasterTrigger::MasterTrigger(const STI::Device::DeviceID& triggerDevice) 
: triggerDevice(triggerDevice), running(true)
{
    status.clear();
}

void MasterTrigger::arm(const std::vector<STI::Device::DeviceID>& ids)
{
	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);

	status.clear();
	// A new arm cycle resets stop. Entering a wait must not lose a stop
	// issued between launching the playback thread and waiting for it.
	running = true;

	for (auto& id : ids) {
		status[id] = MasterTrigger::TriggerStatus::Arming;
	}
}

void MasterTrigger::arm(const DeviceID& id)
{
	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);

	status[id] = MasterTrigger::TriggerStatus::Arming;
}

void MasterTrigger::waitForArm()
{
	//Wait for all devices to be in WaitingForTrigger state; device callback to this when then are ready
	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);

	while (running && !_allStatusMatch(MasterTrigger::TriggerStatus::Waiting)) {
		mtriggerCondition.wait(mtriggerLock);
	}
}

bool MasterTrigger::waitForArmFor(std::chrono::milliseconds timeout, std::vector<DeviceID>& pending)
{
	pending.clear();

	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);

	const auto ready = [this]() {
		return !running || _allStatusMatch(MasterTrigger::TriggerStatus::Waiting);
	};

	if (!mtriggerCondition.wait_for(mtriggerLock, timeout, ready)) {
		for (auto& s : status) {
			if (s.second != MasterTrigger::TriggerStatus::Waiting) {
				pending.push_back(s.first);
			}
		}
		return false;
	}

	return running && _allStatusMatch(MasterTrigger::TriggerStatus::Waiting);
}

bool MasterTrigger::allStatusMatch(const MasterTrigger::TriggerStatus& target)
{
	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);
	return _allStatusMatch(target);
}

bool MasterTrigger::_allStatusMatch(const MasterTrigger::TriggerStatus& target)
{
	bool success = true;

	for (auto& s : status) {
		if (s.second != target) {
			success = false;
			break;
		}
	}
	return success;
}

void MasterTrigger::stop()
{
	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);
	
	running = false;
	mtriggerCondition.notify_all();

}

void MasterTrigger::ready(const STI::Device::DeviceID& id)
{
	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);

	auto it = status.find(id);
	if (it != status.end()) {
		it->second = MasterTrigger::TriggerStatus::Waiting;
	}
	mtriggerCondition.notify_all();
}

void MasterTrigger::triggerFired(const STI::Device::DeviceID& id)
{
	std::unique_lock<std::mutex> mtriggerLock(mtriggerMutex);

	auto it = status.find(id);
	if (it != status.end()) {
		it->second = MasterTrigger::TriggerStatus::Triggered;
	}
	mtriggerCondition.notify_all();
}
