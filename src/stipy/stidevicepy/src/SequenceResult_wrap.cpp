#include "SequenceAnalysisPy.h"
#include <sti/engine/ShotResult.h>

#include <sti/engine/SequenceResult.h>


#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <pybind11/cast.h>


#include <sstream>

using STI::Engine::SequenceResult;


namespace py = pybind11;


namespace {
struct SequenceReader {
    std::shared_ptr<STI::Engine::SequenceInputs> inputs;
    void close() { inputs.reset(); }
};
}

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

    py::class_<SequenceProgress>(m, "SequenceProgress")
        .def_readonly("seqid", &SequenceProgress::seqid)
        .def_readonly("requestId", &SequenceProgress::requestId)
        .def_readonly("index", &SequenceProgress::index)
        .def_readonly("shotID", &SequenceProgress::shotID)
        .def_readonly("entryStatus", &SequenceProgress::entryStatus)
        .def_readonly("saveStatus", &SequenceProgress::saveStatus)
        .def_readonly("finished", &SequenceProgress::finished)
        .def_readonly("total", &SequenceProgress::total);

    py::class_<SequenceMatch>(m, "SequenceMatch")
        .def_readonly("requestId", &SequenceMatch::requestId)
        .def_readonly("key", &SequenceMatch::key)
        .def_readonly("status", &SequenceMatch::status)
        .def_readonly("error", &SequenceMatch::error)
        .def_property_readonly("options", [](const SequenceMatch& match) -> py::object {
            return STI::Python::pythonShotOptions(match.options, match.typedOptions.get());
        })
        .def_property_readonly("result", [](const SequenceMatch& match) -> py::object {
            if (!match.result) return py::none();
            return STI::Python::collectedData(*match.result);
        });

    py::class_<SequenceRow>(m, "SequenceRow")
        .def_readonly("index", &SequenceRow::index)
        .def_readonly("shotID", &SequenceRow::shotID)
        .def_readonly("outcome", &SequenceRow::outcome)
        .def_readonly("matches", &SequenceRow::matches)
        .def_readonly("reason", &SequenceRow::reason);

    py::class_<SequenceReader>(m, "SequenceReader")
        .def("close", &SequenceReader::close)
        .def("__enter__", [](SequenceReader& self) -> SequenceReader& {
            if (!self.inputs) throw std::runtime_error("Sequence reader closed");
            return self;
        }, py::return_value_policy::reference_internal)
        .def("__exit__", [](SequenceReader& self, py::object, py::object, py::object) { self.close(); });
    py::register_exception<STI::Engine::ShotUnavailableError>(m, "ShotUnavailableError", PyExc_RuntimeError);
    py::class_<SequenceResult, std::shared_ptr<SequenceResult>>(m, "SequenceResult")
        .def("retainInputs", [](const SequenceResult& self) {
            auto inputs = self.retainInputs();
            if (!inputs) {
                auto reason = self.inputError();
                throw std::runtime_error(reason.empty() ? "Sequence inputs expired" : reason);
            }
            return SequenceReader{std::move(inputs)};
        })
        .def("loadShot", &SequenceResult::loadShot, py::arg("index"), py::call_guard<py::gil_scoped_release>())
        .def_property_readonly("inputError", &SequenceResult::inputError)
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
