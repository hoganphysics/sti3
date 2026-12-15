#include <sti/engine/ShotResult.h>

#include <sti/engine/SequenceResult.h>


#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/cast.h>


#include <sstream>

using STI::Engine::SequenceResult;


namespace py = pybind11;


void init_SequenceResult(py::module& m)
{
    using namespace STI::Engine;
    py::enum_<SequenceExecution>(m, "SequenceExecution")
        .value("Pending", SequenceExecution::Pending)
        .value("Completed", SequenceExecution::Completed)
        .value("ParseFailed", SequenceExecution::ParseFailed)
        .value("PlayFailed", SequenceExecution::PlayFailed)
        .value("Skipped", SequenceExecution::Skipped)
        .value("Canceled", SequenceExecution::Canceled);
    py::enum_<SequenceSave>(m, "SequenceSave")
        .value("NotAttempted", SequenceSave::NotAttempted)
        .value("Saved", SequenceSave::Saved)
        .value("Partial", SequenceSave::Partial)
        .value("Failed", SequenceSave::Failed);
    py::class_<SequenceOutcome>(m, "SequenceOutcome")
        .def_readonly("execution", &SequenceOutcome::execution)
        .def_readonly("save", &SequenceOutcome::save)
        .def_readonly("reason", &SequenceOutcome::reason)
        .def_readonly("saveReason", &SequenceOutcome::saveReason);

    py::class_<SequenceResult, std::shared_ptr<SequenceResult>>(m, "SequenceResult")
        .def_readonly("seqid", &SequenceResult::seqid)
        .def_readonly("sequence", &SequenceResult::sequence)
        .def_readonly("status", &SequenceResult::status)
        .def_readonly("shots", &SequenceResult::shots)
        .def_readonly("outcomes", &SequenceResult::outcomes)
        .def_readonly("finalized", &SequenceResult::finalized)
        .def_readonly("canceled", &SequenceResult::canceled)
        .def("__eq__",  // operator ==
            [](const SequenceResult& self, const SequenceResult& other) {
                return self.seqid == other.seqid;
            })
        .def("__lt__",  // operator <
            [](const SequenceResult& self, const SequenceResult& other) {
                return self.seqid < other.seqid;
            })
        .def("__repr__",
            [](const SequenceResult& self) {
                std::stringstream s;
                s << "<SequenceResult | " << self.seqid.print() << ">";
                return s.str();
            })
        ;

}
