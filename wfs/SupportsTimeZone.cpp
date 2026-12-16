#include "SupportsTimeZone.h"
#include "StoredQueryConfig.h"
#include <boost/algorithm/string.hpp>
#include <engines/geonames/Engine.h>
#include <macgyver/Exception.h>
#include <macgyver/StringConversion.h>
#include <macgyver/TimeZones.h>

namespace SmartMet::Spine
{
class Reactor;
}  // namespace SmartMet::Spine

namespace bw = SmartMet::Plugin::WFS;

namespace ba = boost::algorithm;

namespace
{
const char* P_TZ = "timeZone";
}

bw::SupportsTimeZone::SupportsTimeZone(SmartMet::Spine::Reactor* reactor,
                                       const StoredQueryConfig::Ptr& config)
    : bw::StoredQueryParamRegistry(config),
      bw::SupportsExtraHandlerParams(config, false),
      bw::RequiresGeoEngine(reactor)
{
  try
  {
      register_scalar_param<std::string>(
          P_TZ,
          "The time zone used in the response.");
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bw::SupportsTimeZone::~SupportsTimeZone() = default;

std::string bw::SupportsTimeZone::get_tz_name(const RequestParameterMap& param_values) const
{
  try
  {
    std::string result = "UTC";
    if (param_values.count(P_TZ))
      result = param_values.get_single<std::string>(P_TZ);
    // Client aliases (local, utctime) are replaced here, engines see only canonical names
    return Fmi::TimeZones::canonical_name(result);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Fmi::TimeZonePtr bw::SupportsTimeZone::get_tz_for_site(double longitude,
                                                        double latitude,
                                                        const std::string& tz_name) const
{
  try
  {
    if (ba::iequals(tz_name, "localtime"))
    {
      return geo_engine->getTimeZone(longitude, latitude);
    }

    return get_time_zone(tz_name);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

Fmi::TimeZonePtr bw::SupportsTimeZone::get_time_zone(const std::string& tz_name) const
{
  try
  {
    std::string name = ba::trim_copy(tz_name);
    if (ba::iequals(name, "utc") or (ba::iequals(name, "gmt")))
      name = "Etc/GMT";
    return geo_engine
        ->getTimeZones()
        .time_zone_from_region(name);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::string bw::SupportsTimeZone::format_local_time(const Fmi::DateTime& utc_time,
                                                    const Fmi::TimeZonePtr& tz)
{
  try
  {
    Fmi::LocalDateTime t1(utc_time, tz);
    std::string result = Fmi::to_iso_extended_string(t1);
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

/**

@page WFS_SQ_TIME_ZONE Time zone parameter

This parameter group adds a single stored query handler parameter @b timeZone, which should be used
to specify time zone.

Following time zone specification formats are supported:
- @b utc or @b gmt (case insensitive) is translated at first to <b>Etc/GMT</b>
- format <i>region/place</i> is supported
- POSIX time zone specification should also work

 */
