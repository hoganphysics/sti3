#include <sti/NetworkDeviceHub.h>
#include <sti/LocalDeviceHub.h>
#include <sti/device/DeviceID.h>
#include <sti/network/DeviceHub.h>
#include <sti/network/HubTrace.h>

#include <sti/utils/TaskScheduler.h>
#include <sti/utils/IntervalTask.h>

#include "NetworkDeviceHubWrapper.h"
#include "ORBManager.h"
#include "RemoteDeviceHub.h"

#include <sstream>
#include <iostream>
#include <algorithm>
#include <chrono>

using STI::Network::NetworkDeviceHub;
using STI::Device::DeviceID;
using STI::Network::LocalDeviceHub;
using STI::Network::ORBManager;
using STI::Network::DeviceHub;
using STI::Network::HubTrace;

namespace {

bool getNetworkHubBool(const STI::Utils::Configuration& config, const std::string& key, bool defaultValue)
{
	std::string value;
	if (!config.getParameter<std::string>("NetworkHub", key, value)) {
		return defaultValue;
	}

	auto normalized = STI::Utils::normalizeStringForLookup(value);
	if (normalized == "true" || normalized == "yes" || normalized == "on" || normalized == "1") {
		return true;
	}
	if (normalized == "false" || normalized == "no" || normalized == "off" || normalized == "0") {
		return false;
	}
	return defaultValue;
}

} // namespace


unsigned NetworkDeviceHub::hubNumber = 0;


NetworkDeviceHub::NetworkDeviceHub(const std::string& nameServiceAddress)
: NetworkDeviceHub(
	HubID(NetworkDeviceHub::nextHubName(), "localhost", 0),
	STI::Utils::Configuration().set("NetworkHub", "NameService", nameServiceAddress))
{
	_usingDefaultHubID = true;
}

NetworkDeviceHub::NetworkDeviceHub(const std::string& nameServiceAddress, const STI::Utils::Configuration& config)
: NetworkDeviceHub(nameServiceAddress, config, HubLifetime::Persistent)
{
}

NetworkDeviceHub::NetworkDeviceHub(const std::string& nameServiceAddress, const STI::Utils::Configuration& config, HubLifetime lifetime)
: NetworkDeviceHub(
	STI::Utils::Configuration().append(config)
		.set("NetworkHub", "NameService", nameServiceAddress), lifetime)
{
}

NetworkDeviceHub::NetworkDeviceHub(const STI::Utils::Configuration& config)
: NetworkDeviceHub(config, HubLifetime::Persistent)
{
}

NetworkDeviceHub::NetworkDeviceHub(const STI::Utils::Configuration& config, HubLifetime lifetime)
: NetworkDeviceHub(
	HubID(
		config.get<std::string>("NetworkHub", "HubName", NetworkDeviceHub::nextHubName()),
		config.get<std::string>("NetworkHub", "HubAddress", "localhost"),
		config.get<unsigned short>("NetworkHub", "HubModule", 0)
		),
	config, lifetime)
{
	_usingDefaultHubID = lifetime == HubLifetime::Transient || !(
			config.includes("NetworkHub", "HubName") 
			&& config.includes("NetworkHub", "HubAddress") 
			&& config.includes("NetworkHub", "HubModule")
		);
}

NetworkDeviceHub::NetworkDeviceHub(const HubID& hubID, const std::string& nameServiceAddress)
: NetworkDeviceHub(hubID, nameServiceAddress, STI::Utils::Configuration())
{
}

NetworkDeviceHub::NetworkDeviceHub(const HubID& hubID, const std::string& nameServiceAddress, const STI::Utils::Configuration& config)
: NetworkDeviceHub(hubID, STI::Utils::Configuration().append(config).set("NetworkHub", "NameService", nameServiceAddress))
{
}

NetworkDeviceHub::NetworkDeviceHub(const HubID& hubID, const STI::Utils::Configuration& config)
: NetworkDeviceHub(hubID, config, HubLifetime::Persistent)
{
}

NetworkDeviceHub::NetworkDeviceHub(const HubID& hubID, const STI::Utils::Configuration& config, HubLifetime lifetime)
: lifetime(lifetime)
{
	_nameServiceAddress = config.get<std::string>("NetworkHub", "NameService", "localhost:2809" /*default*/ );
	_usingDefaultHubID = false;
	useAutoTargetHubIDs = true;		//attempt to auto connect to hubs with HubIDs derived from attached devices targetServerID
	selfRebindEnabled = getNetworkHubBool(config, "SelfRebind", true);
	selfRebindIntervalSeconds = config.get<double>("NetworkHub", "SelfRebindIntervalSeconds", 30.0);
	if (selfRebindIntervalSeconds < 0.1) {
		selfRebindIntervalSeconds = 0.1;
	}
	pruneEnabled = getNetworkHubBool(config, "EnablePrune", false);
	pruneScope = STI::Utils::normalizeStringForLookup(
		config.get<std::string>("NetworkHub", "PruneScope", "OwnIncomingSubtree"));
	pruneIntervalSeconds = config.get<double>("NetworkHub", "PruneIntervalSeconds", 300.0);
	if (pruneIntervalSeconds < 1.0) {
		pruneIntervalSeconds = 1.0;
	}
	pruneFailureThreshold = config.get<unsigned>("NetworkHub", "PruneFailureThreshold", 3);
	if (pruneFailureThreshold < 1) {
		pruneFailureThreshold = 1;
	}
	pruneSuspectSeconds = config.get<double>("NetworkHub", "PruneSuspectSeconds", 600.0);
	if (pruneSuspectSeconds < 0.0) {
		pruneSuspectSeconds = 0.0;
	}

	stiContext = "STI";
	hubObjectName = "TDeviceHub.Object";

	persistence.bindToRootContext = true;
	persistence.bindToTargetContexts = true;

	// STI::Utils::Configuration omniConfig(config.getParameters("omniORB"));
	STI::Utils::Configuration omniConfig;
	omniConfig.set("InitRef", "NameService=corbaname::" + _nameServiceAddress);
	omniConfig.set("omniORB", "clientConnectTimeOutPeriod", "500");

	//Add parameters from config file (overwrites any duplicate entries)
	omniConfig.append(STI::Utils::Configuration().append( config.getParameters("omniORB") ));

	orbmanager = STI::Network::ORBManager::getInstance(omniConfig, "");

	localHub = std::make_shared<LocalDeviceHub>(hubID);
	
	if (orbmanager->initialized()) {
		deviceHubWrapper = std::make_shared<NetworkDeviceHubWrapper>(localHub, lifetime == HubLifetime::Transient);
	}

	refreshHubContext();

	// Refresh local hub connections periodically.
	int refreshTime = 5;	//seconds
	auto refreshTask = std::make_shared<STI::Utils::IntervalTask>("refresh", refreshTime,
		[this]() {
			if (!active) return;
			refreshHubConnections();
			connectToTargetHubs();
			// A target can become eligible after startup, independently of SelfRebind.
			registerHubContext(true);

			if (localHub->numberOfNodes() == 0) {
				//Terminate hub if no nodes are left
				unblock();		// unblock run() if it is blocking
			}
		});

	refreshScheduler = std::make_shared<STI::Utils::TaskScheduler>();
	refreshScheduler->start();
	refreshScheduler->addTask(refreshTask);

	if (lifetime == HubLifetime::Persistent && selfRebindEnabled) {
		auto selfRebindTask = std::make_shared<STI::Utils::IntervalTask>("self-rebind", selfRebindIntervalSeconds,
			[this]() {
				if (active) registerHubContext();
			});
		refreshScheduler->addTask(selfRebindTask);
	}

	if (lifetime == HubLifetime::Persistent && pruneEnabled) {
		auto pruneTask = std::make_shared<STI::Utils::IntervalTask>("nameservice-prune", pruneIntervalSeconds,
			[this]() {
				if (active) pruneHubConnections();
			});
		refreshScheduler->addTask(pruneTask);
	}
}

NetworkDeviceHub::~NetworkDeviceHub()
{
	active = false;
	if (refreshScheduler) refreshScheduler->stop();
	shutdown();
}

std::string NetworkDeviceHub::printNetwork()
{
	return printNetwork(stiContext);
}

std::string NetworkDeviceHub::printNetwork(const std::string& baseContext)
{
	std::string network;

	if (orbmanager != 0) {
		network = orbmanager->printNameTree(baseContext);
	}
	return network;
}

//static
std::string NetworkDeviceHub::printNetwork(const std::string& nameServiceAddress, const std::string& baseContext)
{
	// auto orbmanager = STI::Network::ORBManager::getInstance(nameServiceAddress, "");

	// if (orbmanager != 0) {
	// 	return orbmanager->printNameTree(baseContext);
	// }
	
	// return "";

	STI::Utils::Configuration omniConfig;
	omniConfig.set("InitRef", "NameService=corbaname::" + nameServiceAddress);
	omniConfig.set("omniORB", "clientConnectTimeOutPeriod", "500");

	auto orbmanager = STI::Network::ORBManager::getInstance(omniConfig, "");

	if (orbmanager != 0) {
		return orbmanager->printNameTree(baseContext);
	}
	return "";
}

STI::Network::HubID NetworkDeviceHub::getID() const
{
	if (localHub != 0) {
		return localHub->getID();
	}
	return STI::Network::HubID();
}

NetworkDeviceHub::PersistenceOptions& NetworkDeviceHub::getPersistenceOptions()
{
	return persistence;
}

void NetworkDeviceHub::refreshHubContext()
{
	thisHubContext = makeHubContext(stiContext, localHub->getID());
	hubContextPath = makeHubContextPath(stiContext, localHub->getID());
}

std::string NetworkDeviceHub::nextHubName()
{
	//static method to ensure all default hub names are unique
	hubNumber++;
	return (std::string("NetworkDeviceHub_") + STI::Utils::valueToString(hubNumber));
}


void NetworkDeviceHub::setTargetHubs(const std::vector<std::string>& hubIDs)
{ 
	std::vector<HubID> hids;

	HubID hid;
	for (auto& id : hubIDs) {
		if (HubID::stringToHubID(id, hid)) {
			hids.push_back(hid);
		}
	}
	
	setTargetHubs(hids);
}

void NetworkDeviceHub::setTargetHubs(const std::vector<HubID>& hubIDs)
{
	if (hubIDs.size() == 0) return;		//must specify at least one target hub

	std::lock_guard lock(targetMutex);
	targetHubs.clear();
	useAutoTargetHubIDs = false;		//use specified hubs instead

	for (auto& id : hubIDs) {
		targetHubs.insert(id);
	}
}

void NetworkDeviceHub::addTargetHub(const HubID& hubID)
{
	std::lock_guard lock(targetMutex);
	targetHubs.insert(hubID);
}

std::set<STI::Network::HubID> NetworkDeviceHub::targets()
{
	std::lock_guard lock(targetMutex);
	return targetHubs;
}

void NetworkDeviceHub::addTargetHub(const std::string& hubID)
{
	HubID hid;
	
	if (HubID::stringToHubID(hubID, hid)) {
		addTargetHub(hid);
	}
}


bool NetworkDeviceHub::addDevice(const typename std::shared_ptr<STI::Device::Device>& node)
{
	if (node == 0) return false;
	
	HubID serverHubID;
	std::string nodeTargetServerID = node->getID().getTargetServerID();		//initial guess

	if (useAutoTargetHubIDs && nodeTargetServerID.compare("root") != 0) {

		HubID::stringToHubID(nodeTargetServerID, serverHubID);
		
		// Attempt to find the hub that hosts the target server ID; only work if it's already connected
		if (!findHub(nodeTargetServerID, serverHubID)) {
			std::cerr << "Warning: Unable to find target hub for device " 
				<< node->getID().getID() << " with target server ID " 
				<< nodeTargetServerID << std::endl;
			std::cerr << "Adding device to default hub context: " << serverHubID.getID() << std::endl;
		}
	}

	return addDevice(node, serverHubID);

	if (node != 0) {
		return addNode(node->getID(), node);
	}
	return false;
}

bool NetworkDeviceHub::addDevice(const typename std::shared_ptr<STI::Device::Device>& node, const std::string& serverHubID)
{
	HubID hubID;
	HubID::stringToHubID(serverHubID, hubID);

	return addDevice(node, hubID);
}

bool NetworkDeviceHub::addDevice(const typename std::shared_ptr<STI::Device::Device>& node, const HubID& serverHubID)
{
	bool success = false;

	if (node != 0) {
		success = addNode(node->getID(), node);
	}

	if (success && serverHubID.isValid()) {
		addTargetHub(serverHubID);		//The hub that hosts this device's server
	}

	return success;
}

bool NetworkDeviceHub::addNode(const DeviceID& id, const typename std::shared_ptr<STI::Device::Device>& node)
{
	if (_usingDefaultHubID && localHub != 0 && localHub->numberOfNodes() == 0) {
		//First attached node, and the NetworkDeviceHub is configured with a default HubID
		//By default, the HubID is set to derive from the DeviceID of the first added node,
		//with a prefix prepended to the device name as follows:
		// DeviceID = localhost/0/dev1
		// HubID = localhost/0/Hub::dev1
		// The prefix is automatically added by the HubID class.

		HubID newHubID(id.getName(), id.getAddress(), id.getModule());
		localHub->setID(newHubID);
		refreshHubContext();
	}

	bool success = false;

	if (localHub != 0 && deviceHubWrapper != 0) {
		success = deviceHubWrapper->addNode(id, node);
	}
	
	return success;
}


bool NetworkDeviceHub::findHub(const STI::Device::DeviceID& deviceID, HubID& hubID)
{
	bool found = false;
	std::shared_ptr<RemoteDeviceHub> remoteHub;
	std::stringstream errors;

	//try hint HubID first, if it is live
	auto inputHubID = makeHubContext(stiContext, hubID);

	if (getRemoteHub(inputHubID, remoteHub, errors) && remoteHub->hasNodeID(deviceID)) {
		hubID = remoteHub->getID();
		return true;
	}

	if (orbmanager == nullptr) {
		return false;
	}

	std::vector<std::string> hubCandidates;
	orbmanager->getObjectContexts(stiContext, hubObjectName, hubCandidates);

	//If found, rotate vector so inputHubID is first.
	auto pivot = std::find_if(hubCandidates.begin(), hubCandidates.end(),
		[&inputHubID](const std::string& id) -> bool {
			return id == inputHubID;
		});

	if (pivot != hubCandidates.end()) {
		std::rotate(hubCandidates.begin(), pivot, pivot + 1);
	}

	for (auto& hubContext : hubCandidates) {
		if (getRemoteHub(hubContext, remoteHub, errors) && remoteHub->hasNodeID(deviceID)) {
			hubID = remoteHub->getID();
			found = true;
			break;
		}
	}

	return found;
}

void NetworkDeviceHub::getDeviceIDs(std::set<DeviceID>& ids) const
{
	if (localHub == 0) return;

	localHub->getNodeIDs(ids);
}

bool NetworkDeviceHub::connect(const std::shared_ptr<LocalDeviceHub>& hub)
{
	auto localHubWrapper = std::make_shared<NetworkDeviceHubWrapper>(hub);

	bool success = LocalDeviceHub::connect(deviceHubWrapper, localHubWrapper);
	if (success) {
		cleanupStaleNodeReferencesAfterTopologyChange();
	}
	return success;
}

bool NetworkDeviceHub::unregisterHubContext()
{
	return false;
}

bool NetworkDeviceHub::registerHubContext(bool initialTargetsOnly)
{
	if (lifetime == HubLifetime::Transient) return true;

	// Register this TDeviceHub reference in the NameService:
	// (1)  STI/<Hub ID>/TDeviceHub.Object
	// (2)  STI/<Target Hub ID>/<Hub ID>/TDeviceHub.Object
	// (3)  STI/<Connected Hub ID>/<Hub ID>/TDeviceHub.Object

	bool success = false;
	STI::TNetwork::TDeviceHub_var tDeviceHubLocal;

	if (!NetworkDeviceHubWrapper::getTDeviceHubReference(deviceHubWrapper, tDeviceHubLocal)) {
		std::cerr
			<< "Error: Unable to get TDeviceHub reference from servant." << std::endl;
		return false;
	}

	if (orbmanager == nullptr) {
		return false;
	}

	// (1) Bind primary reference to this Hub under root context
	if (!initialTargetsOnly && persistence.bindToRootContext) {
		success = orbmanager->bindObjectReference(thisHubContext, tDeviceHubLocal.in());
	}
	else {
		success = true;
	}

	std::set<HubID> rebindContextHubs = targets();
	if (!initialTargetsOnly) {
		std::set<HubID> connectedHubs;
		localHub->getHubIDs(connectedHubs);
		rebindContextHubs.insert(connectedHubs.begin(), connectedHubs.end());
	}

	// (2,3) Bind reference to this Hub under target and connected Hub contexts.
	for (auto& rebindContextHub : rebindContextHubs) {
		if (!rebindContextHub.isValid() || rebindContextHub == localHub->getID()) {
			continue;
		}

		if (!persistence.bindToTargetContexts) continue;
		auto& links = deviceHubWrapper->servant();
		auto peer = links.snapshot(rebindContextHub);
		success &= links.publish(rebindContextHub, peer, [&] {
			return orbmanager->bindObjectReference(
				makeHubContext(makeHubContextPath(stiContext, rebindContextHub), localHub->getID()),
				tDeviceHubLocal.in());
		}, initialTargetsOnly);
	}

	return success;
}

void NetworkDeviceHub::shutdown()
{
	disconnect();

	// Keep the ORB alive so it can be reused across hub instances.
	unblock();
}

void NetworkDeviceHub::disconnect()
{
	active = false;
	if (deviceHubWrapper) deviceHubWrapper->servant().acceptLinks(false);
	if (localHub != 0) {
		localHub->clear();
		localHub->disconnect();
	}
}

void NetworkDeviceHub::unblock()
{
	if (orbmanager != 0 && orbmanager->blocking()) {
		orbmanager->unblock();
	}
}

void NetworkDeviceHub::run(bool block)
{
	if (orbmanager == 0) {
		orbmanager = ORBManager::getInstance();
	}

	if (!orbmanager || !deviceHubWrapper) return;
	deviceHubWrapper->servant().acceptLinks(true);

	// Keep accepting callbacks even if naming is temporarily unavailable.
	registerHubContext();

	// Start ORB before reconnect recovery so peers can answer calls from this hub
	// while this hub is also able to answer calls from them.
	if (!orbmanager->running()) {
		orbmanager->run();	//doesn't block
	}

	refreshHubConnections();

	// Attempt to connect to target Hubs of this Hub
	connectToTargetHubs();
	if (!targets().empty()) registerHubContext();
	active = true;

	if (block && orbmanager->running() && !orbmanager->blocking()) {
		orbmanager->block();
	}
}

bool NetworkDeviceHub::refresh()
{
	bool success = true;

	if (orbmanager != 0 && localHub != 0) {
		success &= localHub->refresh(HubTrace());
	}
	else {
		success = false;
	}

	return success;
}

void NetworkDeviceHub::refreshHubConnections()
{
	auto& links = deviceHubWrapper->servant();
	auto configured = targets();
	std::set<HubID> ids;
	localHub->getHubIDs(ids);
	for (const auto& id : ids) {
		if (configured.count(id)) continue;
		auto peer = std::dynamic_pointer_cast<RemoteDeviceHub>(links.snapshot(id));
		if (!peer) continue;
		if (!peer->isConnectedTo(getID())) {
			links.install(id, peer, {});
		}
		else if (peer->policy() == RemoteDeviceHub::Policy::Unknown) {
			auto retry = std::make_shared<RemoteDeviceHub>(peer->getTRef());
			if (retry->getID() == id) links.install(id, peer, retry);
		}
	}

	if (lifetime == HubLifetime::Transient) return;
	std::vector<std::string> incoming;
	orbmanager->getObjectContexts(hubContextPath, hubObjectName, incoming);
	for (const auto& path : incoming) {
		HubID id;
		if (getPeerHubIDFromOwnContext(path, id) && !configured.count(id)) {
			connectRemoteHub(path, id);
		}
	}
}

bool NetworkDeviceHub::cleanupStaleNodeReferencesAfterTopologyChange()
{
	if (localHub == nullptr) {
		return false;
	}

	return localHub->refresh(HubTrace());
}

bool NetworkDeviceHub::getPeerHubIDFromOwnContext(const std::string& hubObjectContext, HubID& peerHubID) const
{
	const std::string prefix = hubContextPath + "/";
	const std::string suffix = "/" + hubObjectName;

	if (hubObjectContext == thisHubContext) {
		return false;
	}
	if (hubObjectContext.rfind(prefix, 0) != 0) {
		return false;
	}
	if (hubObjectContext.size() <= prefix.size() + suffix.size()) {
		return false;
	}
	if (hubObjectContext.compare(hubObjectContext.size() - suffix.size(), suffix.size(), suffix) != 0) {
		return false;
	}

	const std::string peerIDText = hubObjectContext.substr(
		prefix.size(),
		hubObjectContext.size() - prefix.size() - suffix.size());

	return HubID::stringToHubID(peerIDText, peerHubID);
}

bool NetworkDeviceHub::isConnectedHubAlive(const HubID& hubID) const
{
	if (localHub == 0 || !hubID.isValid() || !localHub->containsHub(hubID)) {
		return false;
	}

	std::shared_ptr<DeviceHub> hub;
	return localHub->getHub(hubID, hub) && hub != nullptr && hub->ping();
}

void NetworkDeviceHub::pruneHubConnections()
{
	if (!pruneEnabled || pruneScope != "ownincomingsubtree" || orbmanager == nullptr || localHub == 0) {
		return;
	}

	std::vector<std::string> hubCandidates;
	orbmanager->getObjectContexts(hubContextPath, hubObjectName, hubCandidates);

	std::set<std::string> seenCandidates;
	const auto now = std::chrono::steady_clock::now();

	for (auto& hubContext : hubCandidates) {
		HubID peerHubID;
		if (!getPeerHubIDFromOwnContext(hubContext, peerHubID)) {
			continue;
		}

		seenCandidates.insert(hubContext);

		if (isConnectedHubAlive(peerHubID)) {
			pruneSuspects.erase(hubContext);
			continue;
		}

		std::shared_ptr<RemoteDeviceHub> remoteHub;
		std::stringstream errors;
		if (getRemoteHub(hubContext, remoteHub, errors) && remoteHub->ping()) {
			pruneSuspects.erase(hubContext);
			continue;
		}

		auto suspectIt = pruneSuspects.find(hubContext);
		if (suspectIt == pruneSuspects.end()) {
			suspectIt = pruneSuspects.emplace(
				hubContext,
				PruneSuspect{peerHubID, 1, now, now}).first;
		}
		else {
			suspectIt->second.hubID = peerHubID;
			++suspectIt->second.failureCount;
			suspectIt->second.lastFailure = now;
		}

		const double suspectAgeSeconds =
			std::chrono::duration<double>(now - suspectIt->second.firstFailure).count();

		if (suspectIt->second.failureCount < pruneFailureThreshold
			|| suspectAgeSeconds < pruneSuspectSeconds) {
			continue;
		}

		// One last live check protects against pruning after transient failures.
		if (isConnectedHubAlive(peerHubID)) {
			pruneSuspects.erase(hubContext);
			continue;
		}

		remoteHub.reset();
		errors.str("");
		errors.clear();
		if (getRemoteHub(hubContext, remoteHub, errors) && remoteHub->ping()) {
			pruneSuspects.erase(hubContext);
			continue;
		}

		if (orbmanager->unbindObjectReference(hubContext)) {
			pruneSuspects.erase(hubContext);
		}
	}

	for (auto it = pruneSuspects.begin(); it != pruneSuspects.end(); ) {
		if (seenCandidates.find(it->first) == seenCandidates.end()) {
			it = pruneSuspects.erase(it);
		}
		else {
			++it;
		}
	}
}

void NetworkDeviceHub::connectToTargetHubs()
{
	for (const auto& id : targets()) {
		connectRemoteHub(makeHubContext(stiContext, id), id);
	}
}

std::string NetworkDeviceHub::makeHubContextPath(const std::string& baseContext, const HubID& hubID)
{
	std::stringstream hubContext;
	hubContext << baseContext << "/" << STI::Utils::replaceChars(hubID.getID(), ".", "_");
	return hubContext.str();
}

std::string NetworkDeviceHub::makeHubContext(const std::string& baseContext, const HubID& hubID)
{
	std::stringstream hubContext;
	hubContext << makeHubContextPath(baseContext, hubID) << "/" << hubObjectName;
	return hubContext.str();
}


bool NetworkDeviceHub::connectRemoteHub(const std::string& path, const HubID& id)
{
	auto& links = deviceHubWrapper->servant();
	auto previous = links.snapshot(id);
	auto old = std::dynamic_pointer_cast<RemoteDeviceHub>(previous);
	// A local connection already distributes nodes directly. Neither a
	// configured root nor a stale reverse binding may demote it to a proxy.
	if (previous && !old) return true;
	// Check reciprocity independently of naming. A configured root can stay
	// unavailable after teardown, or be offline while the peer is healthy.
	if (old && !old->isConnectedTo(getID())) {
		if (!links.install(id, old, {})) return false;
		previous.reset();
		old.reset();
	}

	std::shared_ptr<RemoteDeviceHub> candidate;
	std::ostringstream errors;
	if (!getRemoteHub(path, candidate, errors) || candidate->getID() != id) return false;
	if (old) {
		if (old->sameInstance(*candidate)) {
			// A reciprocal link alone does not imply successful delivery.
			if (old->exchanged()) return true;
			return deviceHubWrapper->exchangeNodes(previous, old) &&
				cleanupStaleNodeReferencesAfterTopologyChange();
		}
		// An incoming reverse link may lag behind a replacement. Only
		// the configured stable root can supersede a live connection.
		if (path != makeHubContext(stiContext, id)) return true;
	}

	// A dead previous incarnation cannot acknowledge removeHub.
	if (!candidate->addHub(getID(), deviceHubWrapper) ||
		!deviceHubWrapper->exchangeNodes(previous, candidate)) return false;
	return cleanupStaleNodeReferencesAfterTopologyChange();
}

bool NetworkDeviceHub::getRemoteHub(const std::string& remoteHubContext, std::shared_ptr<RemoteDeviceHub>& remoteHub, std::ostream& errorBuf)
{
	bool success = false;

	// STI::TNetwork::TDeviceHub_var tDeviceHubRemote; // = STI::TNetwork::TDeviceHub::_nil();
	CORBA::Object_var obj;

	//Attempt to find and connect to live hub with remoteHubContext in NameService
	if (orbmanager->getObjectReference(remoteHubContext, obj, errorBuf)) {

		try {
			if (CORBA::is_nil(obj)) return false;
			omniORB::setClientCallTimeout(obj, 1500);
			STI::TNetwork::TDeviceHub_var tDeviceHubRemote = STI::TNetwork::TDeviceHub::_narrow(obj);

			if (!CORBA::is_nil(tDeviceHubRemote)) {
				auto candidateHub = std::make_shared<RemoteDeviceHub>(tDeviceHubRemote);
				if (candidateHub->getID().isValid()) {
					success = true;
					remoteHub = candidateHub;
				}
			}
		}
		catch (const CORBA::Exception&) {
			return false;
		}
	}

	return success && remoteHub != 0;
}

void NetworkDeviceHub::walk(LocalDeviceHub::HubNodeWalker& root) const
{
	if (localHub != 0) {
		localHub->walk(root);
	}
}
