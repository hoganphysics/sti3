#ifndef STI_ENGINE_ENGINEJOBID_H
#define STI_ENGINE_ENGINEJOBID_H

#include <sti/engine/ParseID.h>
#include <sti/engine/ShotID.h>


namespace STI
{
namespace Engine
{

enum class EventEngineJobType { Parse, Play, Sequence };


class EngineJobID
{
public:

    EngineJobID() : type(EventEngineJobType::Parse) {}
    EngineJobID(const ParseID& parseID) : type(EventEngineJobType::Parse), pid(parseID) {}
    EngineJobID(const ShotID& shotID) : type(EventEngineJobType::Play), pid(shotID.parseID), sid(shotID) {}
    EngineJobID(const SequenceID& sequenceID) : type(EventEngineJobType::Sequence), seqid(sequenceID) {}

    EngineJobID(const EventEngineJobType& type, const ParseID& pid, const ShotID& sid, 
        const SequenceID& seqid, const STI::Utils::TimeStamp& runTime)
    : type(type), pid(pid), sid(sid), seqid(seqid), runTime(runTime) {}
   
    
    bool operator==(const EngineJobID& rhs) const
    {
        if(type == rhs.type) {
            switch(type) {
                case EventEngineJobType::Parse:
                    return pid == rhs.pid;
                break;
                case EventEngineJobType::Play:
                    return sid == rhs.sid;
                break;
                case EventEngineJobType::Sequence:
                    return seqid == rhs.seqid;
                break;
            } 
        }
        return false;
    }

    // Registry identity only. Scheduling across types uses entry submission time.
    bool operator<(const EngineJobID& rhs) const
    {
        if (type != rhs.type) return type < rhs.type;
        switch (type) {
            case EventEngineJobType::Parse: return pid < rhs.pid;
            case EventEngineJobType::Play: return sid < rhs.sid;
            case EventEngineJobType::Sequence: return seqid < rhs.seqid;
        }
        return false;
    }

    EventEngineJobType type;
    
    ParseID pid;
    ShotID sid;
    SequenceID seqid;

    STI::Utils::TimeStamp runTime;  //time job was run

};


} //Engine
} //STI

#endif
