// A local scan canceled before playback still has a row for each repeat.
#include <sti/LocalDevice.h>
#include <sti/device/PersistenceManager.h>
#include <sti/engine/AddSequenceStatus.h>
#include <sti/engine/EventEngineScheduler.h>
#include <sti/engine/SequenceResult.h>
#include <iostream>

int main()
{
    using namespace STI::Engine;
    STI::Device::LocalDevice device("ScanExample", "127.0.0.1", 1, "root");
    std::shared_ptr<EventEngineScheduler> scheduler;
    std::shared_ptr<STI::Device::PersistenceManager> persistence;
    if (!device.getEngineScheduler(scheduler) || !device.getPersistenceManager(persistence)) return 1;

    auto plan = std::make_shared<Sequence>(SequenceType::Closed);
    ParsedVar x;
    x.name = "x";
    x.setParentGroup(nullptr);
    x.value = 3.0;
    plan->repeats = 1;  // One extra run. Both rows must be supplied explicitly.
    plan->addEntry(SequenceIndex(0, 0), {x});
    plan->addEntry(SequenceIndex(0, 1), {x});
    auto id = scheduler->addSequence(plan, plan->shotConfig.jobSourceID).seqid;
    scheduler->cancelSequence(id);

    // No workers were started. For active runs wait for the sequence completion message.
    std::shared_ptr<SequenceResult> result;
    if (!persistence->getSequenceResult(id, result) || !result->finalized) return 1;
    for (const auto& [index, row] : result->outcomes) {
        const auto& entry = result->sequence->sequenceTable.at(index);
        if (row.execution != SequenceExecution::Canceled || row.save != SequenceSave::NotAttempted) return 1;
        std::cout << index.print() << " " << entry.print()
                  << " execution=Canceled save=NotAttempted " << row.reason << "\n";
    }
    return result->outcomes.size() == 2 ? 0 : 1;
}
