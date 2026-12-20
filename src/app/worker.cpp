// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/worker.h"

#include <QThread>

#include <objbase.h>

#include <algorithm>

namespace sexton {

QThreadPool* AppPool()
{
    // Blocking work (disks, the network, other processes' COM servers) waits
    // far more than it computes, so the pool is wider than the core count.
    static QThreadPool* pool = [] {
        auto* p = new QThreadPool;
        p->setMaxThreadCount(std::max(8, QThread::idealThreadCount()));
        p->setExpiryTimeout(30'000);
        return p;
    }();
    return pool;
}

ComScope::ComScope(Apartment apartment)
{
    const DWORD model = apartment == Apartment::Single ? COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE
                                                       : COINIT_MULTITHREADED;
    const HRESULT hr = CoInitializeEx(nullptr, model);
    uninit_ = SUCCEEDED(hr);
    // RPC_E_CHANGED_MODE: the thread is already in the other apartment,
    // which still leaves COM usable from it.
    ok_ = SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
}

ComScope::~ComScope()
{
    if (uninit_) {
        CoUninitialize();
    }
}

}  // namespace sexton
