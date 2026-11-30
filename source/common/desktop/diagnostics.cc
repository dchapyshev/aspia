//
// Aspia Project
// Copyright (C) 2016-2026 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "common/desktop/diagnostics.h"

#if defined(Q_OS_WINDOWS) && defined(Q_PROCESSOR_X86)
#include <QtEndian>

#include "base/cpuid_util.h"
#include "base/logging.h"
#include "base/win/registry.h"
#endif // defined(Q_OS_WINDOWS) && defined(Q_PROCESSOR_X86)

namespace {

#if defined(Q_OS_WINDOWS) && defined(Q_PROCESSOR_X86)

//--------------------------------------------------------------------------------------------------
bool readMicrocodeRevision(quint32* revision)
{
    RegKey key(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", KEY_READ);
    if (!key.isValid())
    {
        LOG(ERROR) << "Unable to open processor key, microcode revision is unknown";
        return false;
    }

    QByteArray value;
    LONG status = key.readValueBIN("Update Revision", &value);
    if (status != ERROR_SUCCESS || value.size() < 4)
    {
        LOG(ERROR) << "Unable to read microcode revision:" << status << "size:" << value.size();
        return false;
    }

    // For AMD processors the revision is in the low 32 bits of the value.
    *revision = qFromLittleEndian<quint32>(value.constData());
    return true;
}

//--------------------------------------------------------------------------------------------------
bool isZenbleedDetected()
{
    struct FixedMicrocode
    {
        quint32 model;
        quint32 stepping;
        quint32 revision;
    };

    // The first microcode revisions with the fix (amd_zenbleed_microcode of the Linux kernel).
    static const FixedMicrocode kFixedMicrocode[] =
    {
        { 0x31, 0x0, 0x0830107b },
        { 0x60, 0x1, 0x0860010c },
        { 0x68, 0x1, 0x08608107 },
        { 0x71, 0x0, 0x08701033 },
        { 0xa0, 0x0, 0x08a00009 }
    };

    // "AuthenticAMD" in EBX, EDX, ECX.
    CpuidUtil cpuid(0);
    if (cpuid.ebx() != 0x68747541 || cpuid.edx() != 0x69746e65 || cpuid.ecx() != 0x444d4163)
        return false;

    cpuid.get(1);

    // In a virtual machine the processor and microcode of the host are not visible.
    if (cpuid.ecx() & (1u << 31))
        return false;

    // The error appears only in AVX code.
    if (!(cpuid.ecx() & (1u << 28)))
        return false;

    const quint32 signature = cpuid.eax();
    const quint32 base_family = (signature >> 8) & 0xF;
    if (base_family != 0xF)
        return false;

    const quint32 family = base_family + ((signature >> 20) & 0xFF);
    const quint32 model = ((signature >> 16) & 0xF) << 4 | ((signature >> 4) & 0xF);
    const quint32 stepping = signature & 0xF;

    if (family != 0x17)
        return false;

    const bool is_zen2 = (model >= 0x30 && model <= 0x4f) || (model >= 0x60 && model <= 0x7f) ||
        (model >= 0x90 && model <= 0x91) || (model >= 0xa0 && model <= 0xaf);
    if (!is_zen2)
        return false;

    quint32 revision = 0;
    if (!readMicrocodeRevision(&revision))
        return false;

    LOG(INFO) << "Zen 2 processor, model:" << Qt::hex << model << "stepping:" << stepping
              << "microcode revision:" << revision;

    // A processor that is missing from the table has no microcode with the fix.
    for (const FixedMicrocode& fixed : kFixedMicrocode)
    {
        if (fixed.model == model && fixed.stepping == stepping)
            return revision < fixed.revision;
    }

    return true;
}

#endif // defined(Q_OS_WINDOWS) && defined(Q_PROCESSOR_X86)

} // namespace

//--------------------------------------------------------------------------------------------------
// static
Diagnostics::Result Diagnostics::checkZenbleed()
{
    Result result;
    result.name = "Processor microcode without the Zenbleed fix (CVE-2023-20593)";
    result.url = "https://aspia.org/docs/known-issues#zen2-colored-spots";
#if defined(Q_OS_WINDOWS) && defined(Q_PROCESSOR_X86)
    result.detected = isZenbleedDetected();
#endif // defined(Q_OS_WINDOWS) && defined(Q_PROCESSOR_X86)

    return result;
}
