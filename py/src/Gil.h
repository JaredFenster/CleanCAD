#pragma once

#include <Python.h>

namespace cc::py {

// The GIL let go while it lives, if this thread holds it: a binding's long native work lets other Python threads run, and a
// call carried to the main thread (which runs it holding no GIL) is safe to make in it.
class NoGil {
public:
    NoGil() : m_state(Py_IsInitialized() && PyGILState_Check() ? PyEval_SaveThread() : nullptr) {}
    ~NoGil()
    {
        if (m_state)
            PyEval_RestoreThread(m_state);
    }
    NoGil(const NoGil&) = delete;
    NoGil& operator=(const NoGil&) = delete;

private:
    PyThreadState* m_state;
};

} // namespace cc::py
