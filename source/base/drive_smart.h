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
// These parsers are for the data about a physical drive. The drive makes this data, and the
// operating system only reads this data. Thus, the layouts here are the same on all operating
// systems. Only the procedure to get the data is different for each operating system.
//

#ifndef BASE_DRIVE_SMART_H
#define BASE_DRIVE_SMART_H

#include <QByteArray>
#include <QList>

#include <string>

// This is the identification data of an ATA drive.
class AtaIdentify
{
public:
    // |buffer| is the 512-byte IDENTIFY DEVICE block from the IDENTIFY DEVICE command.
    explicit AtaIdentify(const QByteArray& buffer);
    ~AtaIdentify() = default;

    // This is the number of bytes in the IDENTIFY DEVICE block.
    static constexpr qsizetype kDataSize = 512;

    bool isValid() const { return valid_; }
    const std::string& model() const { return model_; }
    const std::string& serialNumber() const { return serial_number_; }
    const std::string& firmwareRevision() const { return firmware_revision_; }

    // Nominal media rotation rate in RPM. 0 when the drive does not report a rate, which is also
    // the case for solid state drives.
    quint32 rotationRate() const { return rotation_rate_; }

    bool isSolidState() const { return solid_state_; }

    // Size of the drive cache in bytes. 0 when not reported.
    quint32 bufferSize() const { return buffer_size_; }

    bool isRemovable() const { return removable_; }
    bool isSmartSupported() const { return smart_supported_; }
    bool isSmartEnabled() const { return smart_enabled_; }

private:
    std::string model_;
    std::string serial_number_;
    std::string firmware_revision_;
    quint32 rotation_rate_ = 0;
    quint32 buffer_size_ = 0;
    bool solid_state_ = false;
    bool removable_ = false;
    bool smart_supported_ = false;
    bool smart_enabled_ = false;
    bool valid_ = false;

    Q_DISABLE_COPY_MOVE(AtaIdentify)
};

// The S.M.A.R.T. data of an ATA drive is a vendor-specific table of normalized attributes.
class AtaSmart
{
public:
    // |attributes| is the 512-byte sector from SMART READ DATA, and |thresholds| is the sector from
    // SMART READ THRESHOLDS. |thresholds| can be empty if the drive gives no data for SMART READ
    // THRESHOLDS. If |thresholds| is empty, all the thresholds are 0.
    AtaSmart(const QByteArray& attributes, const QByteArray& thresholds);
    ~AtaSmart() = default;

    enum StatusFlag : quint16
    {
        // The values of attributes with this flag usually decrease during the drive life. A value
        // at the threshold shows that a failure will occur. Other attributes only give statistics.
        STATUS_FLAG_PRE_FAILURE     = 0x0001,
        STATUS_FLAG_ONLINE          = 0x0002,
        STATUS_FLAG_PERFORMANCE     = 0x0004,
        STATUS_FLAG_ERROR_RATE      = 0x0008,
        STATUS_FLAG_EVENT_COUNT     = 0x0010,
        STATUS_FLAG_SELF_PRESERVING = 0x0020
    };

    struct Attribute
    {
        // Vendor specific meaning, but the widely used identifiers are the same across vendors.
        quint8 id = 0;

        // Bit mask of StatusFlag.
        quint16 status_flags = 0;

        // Normalized current and lifetime worst values. Higher is better.
        quint8 value = 0;
        quint8 worst_value = 0;

        // |value| at or below the threshold means the attribute failed. 0 means the drive does not
        // define a threshold for the attribute.
        quint8 threshold = 0;

        // 48-bit vendor specific counter. Its meaning depends on |id| and on the drive model.
        quint64 raw = 0;
    };

    bool isValid() const { return !attributes_.isEmpty(); }
    const QList<Attribute>& attributes() const { return attributes_; }

private:
    QList<Attribute> attributes_;

    Q_DISABLE_COPY_MOVE(AtaSmart)
};

// The health information of an NVMe drive is always the same set of counters with names.
class NvmeSmart
{
public:
    // |health_log| is the 512-byte SMART / Health Information log page (log identifier 02h).
    explicit NvmeSmart(const QByteArray& health_log);
    ~NvmeSmart() = default;

    // This is the identifier of the health log page that contains the data for this class.
    static constexpr quint8 kHealthLogPageId = 0x02;

    // This is the number of bytes in the health log page.
    static constexpr qsizetype kHealthLogSize = 512;

    // This is the number of temperature sensor fields in the health log page.
    static constexpr int kTemperatureSensorCount = 8;

    enum CriticalWarning : quint8
    {
        CRITICAL_WARNING_SPARE_BELOW_THRESHOLD   = 0x01,
        CRITICAL_WARNING_TEMPERATURE             = 0x02,
        CRITICAL_WARNING_RELIABILITY_DEGRADED    = 0x04,
        CRITICAL_WARNING_READ_ONLY               = 0x08,
        CRITICAL_WARNING_VOLATILE_BACKUP_FAILED  = 0x10,
        CRITICAL_WARNING_PERSISTENT_MEMORY_ERROR = 0x20
    };

    struct HealthInfo
    {
        // Bit mask of CriticalWarning.
        quint8 critical_warning = 0;

        // Temperatures are in Kelvin as reported by the drive. 0 means not reported.
        quint16 composite_temperature = 0;
        quint16 temperature_sensor[kTemperatureSensorCount] = {};

        // Percentage of the remaining spare capacity and the threshold below which the drive
        // reports CRITICAL_WARNING_SPARE_BELOW_THRESHOLD.
        quint8 available_spare = 0;
        quint8 available_spare_threshold = 0;

        // Estimated wear of the drive in percent of its rated endurance. May exceed 100.
        quint8 percentage_used = 0;

        // The counters below are 128-bit at the source and are truncated to their low 64 bits.

        // One data unit is 1000 blocks of 512 bytes.
        quint64 data_units_read = 0;
        quint64 data_units_written = 0;

        quint64 host_read_commands = 0;
        quint64 host_write_commands = 0;
        quint64 controller_busy_time = 0; // minutes
        quint64 power_cycles = 0;
        quint64 power_on_hours = 0;
        quint64 unsafe_shutdowns = 0;
        quint64 media_errors = 0;
        quint64 error_log_entries = 0;

        // Time the drive spent above its warning and critical temperature thresholds.
        quint32 warning_temperature_time = 0; // minutes
        quint32 critical_temperature_time = 0; // minutes
    };

    bool isValid() const { return valid_; }
    const HealthInfo& healthInfo() const { return health_info_; }

private:
    HealthInfo health_info_;
    bool valid_ = false;

    Q_DISABLE_COPY_MOVE(NvmeSmart)
};

#endif // BASE_DRIVE_SMART_H
