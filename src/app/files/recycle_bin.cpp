// SPDX-License-Identifier: GPL-3.0-or-later
#include "recycle_bin.h"

#include "com_util.h"

#include "app/worker.h"

#include <windows.h>

#include <shellapi.h>

namespace sexton::files {

RecycleBin::RecycleBin(QObject* parent) : QObject(parent)
{
    refresh();
}

RecycleBin::Totals RecycleBin::Query()
{
    SHQUERYRBINFO info{};
    info.cbSize = sizeof(info);
    Totals t;
    // Null root: every drive's bin together, as the Recycle Bin folder shows.
    if (SUCCEEDED(SHQueryRecycleBinW(nullptr, &info))) {
        t.count = info.i64NumItems;
        t.bytes = info.i64Size;
    }
    return t;
}

void RecycleBin::setBusy(bool on)
{
    if (busy_ != on) {
        busy_ = on;
        Q_EMIT busyChanged();
    }
}

void RecycleBin::refresh()
{
    const quint64 generation = ++generation_;
    sexton::RunAsync(this, []() { return Query(); }, [this, generation](Totals t) {
        if (generation != generation_) {
            return;
        }
        count_ = t.count;
        bytes_ = t.bytes;
        Q_EMIT changed();
    });
}

void RecycleBin::empty()
{
    if (busy_) {
        return;
    }
    setBusy(true);
    sexton::RunAsync(
        this,
        []() {
            const HRESULT hr =
                SHEmptyRecycleBinW(nullptr, nullptr, SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
            // An already empty bin answers with an error on some builds; an
            // empty bin afterwards is what was asked for either way.
            const bool ok = SUCCEEDED(hr) || Query().count == 0;
            return ok ? QString() : ErrorText(hr);
        },
        [this](QString error) {
            setBusy(false);
            Q_EMIT emptied(error.isEmpty(), error);
            refresh();
        });
}

}  // namespace sexton::files
