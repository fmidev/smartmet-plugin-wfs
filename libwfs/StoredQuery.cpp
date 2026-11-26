#include "StoredQuery.h"
#include "FeatureID.h"
#include "RequestParameterMap.h"
#include "StandardPresentationParameters.h"
#include "StoredQueryConfig.h"
#include "StoredQueryHandlerBase.h"
#include "StoredQueryMap.h"
#include "StoredQueryParamDef.h"
#include "WfsConst.h"
#include "WfsException.h"
#include "XmlParameterExtractor.h"
#include "XmlUtils.h"
#include <boost/algorithm/string.hpp>
#include <macgyver/DistanceParser.h>
#include <macgyver/Exception.h>
#include <macgyver/StringConversion.h>
#include <spine/HTTP.h>
#include <algorithm>
#include <cassert>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

namespace ba = boost::algorithm;
namespace bw = SmartMet::Plugin::WFS;
namespace bwx = SmartMet::Plugin::WFS::Xml;

namespace
{
void check_param_max_occurs(int actual_count,
                                   int max_occurs,
                                   const std::string& location,
                                   const std::string& param_name);

void check_param_min_occurs(int actual_count,
                                   int min_occurs,
                                   const std::string& location,
                                   const std::string& param_name);
}  // namespace

bwx::ParameterExtractor bw::StoredQuery::param_extractor;

bw::StoredQuery::StoredQuery() = default;

bw::StoredQuery::~StoredQuery() = default;

bw::QueryBase::QueryType bw::StoredQuery::get_type() const
{
  return STORED_QUERY;
}

std::string bw::StoredQuery::get_cache_key() const
{
  return cache_key;
}

std::shared_ptr<bw::StoredQuery> bw::StoredQuery::create_from_kvp(
    const std::string& language,
    const StandardPresentationParameters& spp,
    const SmartMet::Spine::HTTP::Request& http_request,
    const bw::StoredQueryMap& stored_query_map)
{
  try
  {
    bool redirect = false;
    std::string query_id;
    std::string redirected_query_id;
    std::set<std::string> redirect_id_set;

    if (not get_kvp_stored_query_id(http_request, &query_id))
    {
      Fmi::Exception exception(BCP, "Failed to extract 'storedquery_id'!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }

    redirect_id_set.insert(query_id);

    std::shared_ptr<bw::StoredQuery> query(new bw::StoredQuery);

    for (bool more = true; more; more = redirect)
    {
      query->language = language;

      // Get stored query handler object by storedquery_id parameter value
      query->handler = stored_query_map.get_handler_by_name(query_id);

      // Extract KVP query parameters convert them to appropriate types
      auto config = query->handler->get_config();
      bw::StoredQuery::extract_kvp_parameters(http_request, *config, *query);
      query->params = query->handler->process_params(query_id, query->orig_params);

      redirected_query_id = "";
      redirect = query->handler->redirect(*query, redirected_query_id);
      if (redirect)
      {
        if (redirect_id_set.insert(redirected_query_id).second and (!redirected_query_id.empty()))
        {
          query_id = redirected_query_id;
        }
        else
        {
          throw Fmi::Exception(
              BCP,
              "SmartMet::Plugin::WFS::StoredQuery::create_from_xml: invalid"
              " stored query redirect");
        }
      }
    }

    query->id = query_id;
    query->debug_format = spp.get_output_format() == "debug";
    // We do not need query sequence number here

    bw::FeatureID feature_id(query_id, query->params->get_map(true), 0);
    feature_id.add_param("source", query->handler->get_data_source());
    feature_id.add_param("language", language);
    if (query->debug_format)
      feature_id.add_param("debugFormat", 1);
    // Let the handler add a qualifier (e.g. the latest model origin time) so
    // that the response cache is invalidated when the underlying data changes.
    const std::string cache_key_qualifier =
        query->handler->get_cache_key_qualifier(*query->params);
    if (!cache_key_qualifier.empty())
      feature_id.add_param("cacheKeyQualifier", cache_key_qualifier);
    query->cache_key = feature_id.get_id();
    query->set_stale_seconds(query->handler->get_config()->get_expires_seconds());

    return query;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<bw::StoredQuery> bw::StoredQuery::create_from_xml(
    const std::string& language,
    const StandardPresentationParameters& spp,
    const xercesc::DOMElement& element,
    const bw::StoredQueryMap& stored_query_map)
{
  try
  {
    bool redirect = false;
    std::string query_id;
    std::string redirected_query_id;
    std::set<std::string> redirect_id_set;

    if (not get_xml_stored_query_id(element, &query_id))
    {
      Fmi::Exception exception(BCP, "Failed to extract stored query ID!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }

    redirect_id_set.insert(query_id);

    std::shared_ptr<bw::StoredQuery> query(new bw::StoredQuery);

    for (bool more = true; more; more = redirect)
    {
      query->language = language;

      // Get stored query handler object by storedquery_id parameter value
      query->handler = stored_query_map.get_handler_by_name(query_id);

      // Extract KVP query parameters convert them to appropriate types
      auto config = query->handler->get_config();
      bw::StoredQuery::extract_xml_parameters(element, *config, *query);
      query->params = query->handler->process_params(query_id, query->orig_params);

      redirected_query_id = "";
      redirect = query->handler->redirect(*query, redirected_query_id);
      if (redirect)
      {
        if (redirect_id_set.insert(redirected_query_id).second and (!redirected_query_id.empty()))
        {
          query_id = redirected_query_id;
        }
        else
        {
          throw Fmi::Exception(
              BCP,
              "SmartMet::Plugin::WFS::StoredQuery::create_from_xml: invalid"
              " stored query redirect");
        }
      }
    }

    query->id = query_id;
    query->debug_format = spp.get_output_format() == "debug";

    bw::FeatureID feature_id(query_id, query->params->get_map(true), 0);
    feature_id.add_param("source", query->handler->get_data_source());
    feature_id.add_param("language", language);
    if (query->debug_format)
      feature_id.add_param("debugFormat", 1);
    // Let the handler add a qualifier (e.g. the latest model origin time) so
    // that the response cache is invalidated when the underlying data changes.
    const std::string cache_key_qualifier =
        query->handler->get_cache_key_qualifier(*query->params);
    if (!cache_key_qualifier.empty())
      feature_id.add_param("cacheKeyQualifier", cache_key_qualifier);
    query->cache_key = feature_id.get_id();
    query->set_stale_seconds(query->handler->get_config()->get_expires_seconds());

    return query;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::shared_ptr<bw::StoredQuery> bw::StoredQuery::create_from_feature_id(
    const std::string& feature_id_str,
    const StoredQueryMap& sq_map,
    const bw::StoredQuery& orig_query)
{
  try
  {
    std::shared_ptr<bw::FeatureID> feature_id = bw::FeatureID::create_from_id(feature_id_str);
    const std::string& query_id = feature_id->get_stored_query_id();

    std::shared_ptr<bw::StoredQuery> query(new bw::StoredQuery);
    query->id = query_id;
    std::shared_ptr<bw::RequestParameterMap> param_map(
	new RequestParameterMap(feature_id->get_params(),
				sq_map.use_case_sensitive_params()));
    query->params = param_map;
    query->orig_params = param_map;
    query->handler = sq_map.get_handler_by_name(query_id);

    // The decoded parameters are used as such by the handler, so they must pass the
    // same limits as the parameters of an ordinary request would
    query->handler->check_processed_params(*param_map);

    query->language = orig_query.language;
    query->debug_format = orig_query.debug_format;

    bw::FeatureID cache_feature_id(query_id, query->params->get_map(true), 0);
    cache_feature_id.add_param("source", query->handler->get_data_source());
    cache_feature_id.add_param("language", query->language);
    if (query->debug_format)
      cache_feature_id.add_param("debugFormat", 1);
    const std::string cache_key_qualifier =
        query->handler->get_cache_key_qualifier(*query->params);
    if (!cache_key_qualifier.empty())
      cache_feature_id.add_param("cacheKeyQualifier", cache_key_qualifier);
    query->cache_key = cache_feature_id.get_id();
    query->set_stale_seconds(query->handler->get_config()->get_expires_seconds());

    return query;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredQuery::execute(std::ostream& output, const std::string& language, const std::optional<std::string>& hostname) const
{
  try
  {
    assert(handler != nullptr);

    handler->query(*this, language, hostname, output);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

SmartMet::Spine::Value bw::StoredQuery::get_param(const std::string& name) const
{
  try
  {
    // Note: get_map returns a copy, which must outlive the iterators and the value read from it
    const auto param_map = params->get_map(false);
    auto range = param_map.equal_range(name);
    if (range.first == range.second)
    {
      Fmi::Exception exception(BCP, "Mandatory parameter '" + name + "' missing!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }

    const SmartMet::Spine::Value v = (range.first++)->second;

    if (range.first != range.second)
    {
      Fmi::Exception exception(BCP, "'" + name + "' specified more than once!");
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }

    return v;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::vector<SmartMet::Spine::Value> bw::StoredQuery::get_param_values(const std::string& name) const
{
  try
  {
    std::vector<SmartMet::Spine::Value> result = params->get_values(name);
    return result;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bool bw::StoredQuery::get_kvp_stored_query_id(const SmartMet::Spine::HTTP::Request& http_request,
                                              std::string* stored_query_id)
{
  try
  {
    // Verify whether we have request=getFeature in HTTP request
    auto request = http_request.getParameter("request");

    if (not request)
      return false;

    if (not ba::iequals(*request, "getFeature") and not ba::iequals(*request, "getPropertyValue"))
      return false;

    // Verify whether we have storedquery_id in HTTP request parameters and return it
    // if found.
    auto sqi = http_request.getParameter("storedquery_id");
    if (sqi)
    {
      *stored_query_id = *sqi;
      return true;
    }

    return false;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

bool bw::StoredQuery::get_xml_stored_query_id(const xercesc::DOMElement& query_root,
                                              std::string* stored_query_id)
{
  try
  {
    try
    {
      const std::string ns = bwx::to_string(query_root.getNamespaceURI());
      const std::string name = bwx::to_string(query_root.getLocalName());
      if ((ns == WFS_NAMESPACE_URI) and (name == "StoredQuery"))
      {
        const std::string id = bwx::get_mandatory_attr(query_root, WFS_NAMESPACE_URI, "id");
        *stored_query_id = id;
        return true;
      }
      return false;
    }
    catch (...)
    {
      Fmi::Exception exception(BCP, "Operation failed!", nullptr);
      if (exception.getExceptionByParameterName(WFS_EXCEPTION_CODE) == nullptr)
        exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

namespace
{
// Throw for a stored query parameter conflicting with an earlier one
[[noreturn]] void throw_conflicting_param(const char* method,
                                          const std::string& name,
                                          const bw::StoredQueryConfig::ParamDesc* param_desc)
{
  std::string sep = " ";
  std::ostringstream msg;
  msg << method << ": stored query parameter '" << name << "' conflicts with";
  for (const auto& it : param_desc->conflicts_with)
  {
    msg << sep << "'" << it << "'";
    sep = ", ";
  }
  Fmi::Exception exception(BCP, msg.str());
  exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
  throw exception;
}

// Read and insert the value(s) of a KVP stored query parameter
void insert_kvp_values(bw::RequestParameterMap& params,
                       const std::string& param_name,
                       const std::string& value_str,
                       const bw::StoredQueryConfig::ParamDesc& param_desc)
{
  const bw::StoredQueryParamDef& param_def = param_desc.param_def;

  if (param_def.isArray())
  {
    std::vector<std::string> parts;
    ba::split(parts, value_str, ba::is_any_of(","));
    // FIXME: unescape parts if needed (for example escaped ','
    std::vector<SmartMet::Spine::Value> new_values = param_def.readValues(parts);
    for (const auto& value : new_values)
    {
      value.check_limits(param_desc.lower_limit, param_desc.upper_limit);
      params.insert_value(param_name, value);
    }
  }
  else
  {
    SmartMet::Spine::Value value;
    if (Fmi::ascii_tolower_copy(param_name) == "maxdistance")
      value = SmartMet::Spine::Value(Fmi::DistanceParser::parse_meter(value_str));
    else
      value = param_def.readValue(value_str);

    value.check_limits(param_desc.lower_limit, param_desc.upper_limit);
    params.insert_value(param_name, value);
  }
}
}  // namespace

void bw::StoredQuery::extract_kvp_parameters(const SmartMet::Spine::HTTP::Request& request,
                                             const StoredQueryConfig& config,
                                             bw::StoredQuery& query)
{
  try
  {
    const char* method = "SmartMet::Plugin::WFS::StoredQuery::extract_kvp_parameters";

    query.params = std::make_shared<bw::RequestParameterMap>(config.use_case_sensitive_params());
    query.orig_params = query.params;
    query.skipped_params.clear();

//    auto param_desc_map = config.get_param_descriptions();

    const auto& params = request.getParameterMap();

     std::multiset<std::string> param_name_set;
    std::set<std::string> forbidden;

    for (const auto& item : params)
    {
      const std::string& param_name = item.first;
      const std::string& value_str = item.second;

      const auto* param_desc = config.get_param_desc(param_name);

      // The occurrences and conflicts are checked using the configured name, since the request
      // may spell the name differently when the parameters are not case sensitive
      const std::string& desc_name = (param_desc != nullptr ? param_desc->name : param_name);

      if (forbidden.count(Fmi::ascii_tolower_copy(desc_name)))
        throw_conflicting_param(method, item.first, param_desc);

      if (param_desc == nullptr)
      {
        /* Skip unknown parameters (required to support GetFeatureById) */
        /* Save skipped parameters information however for logging purposes */
        std::ostringstream msg;
        msg << param_name << "="
            << "'" << value_str << "'";
        query.skipped_params.push_back(msg.str());
      }
      else
      {
        // Parameter is not yet processed, therefore compare with count + 1
        check_param_max_occurs(param_name_set.count(desc_name) + 1,
                               param_desc->max_occurs,
                               "SmartMet::Plugin::WFS::StoredQuery::extract_kvp_parameters",
                               param_name);

        try
        {
          insert_kvp_values(*query.params, param_name, value_str, *param_desc);

          for (const auto & it : param_desc->conflicts_with)
          {
            forbidden.insert(Fmi::ascii_tolower_copy(it));
          }

          param_name_set.insert(desc_name);
        }
        catch (...)
        {
          std::ostringstream msg;
          msg << "While parsing value '" << value_str << "' of request parameter '" << param_name
              << "'";
          Fmi::Exception exception(BCP, "Operation failed!", nullptr);
          exception.addDetail(msg.str());
          throw exception;
        }
      }
    }

    // Now verify that all mandatory parameters are specified enough times
    for (const auto& param_desc : config.get_param_descriptions())
    {
      check_param_min_occurs(param_name_set.count(param_desc.second.name),
                             param_desc.second.min_occurs,
                             "SmartMet::Plugin::WFS::StoredQuery::extract_xml_parameters",
                             param_desc.second.name);
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void bw::StoredQuery::extract_xml_parameters(const xercesc::DOMElement& query_root,
                                             const StoredQueryConfig& config,
                                             bw::StoredQuery& query)
{
  try
  {
    const char* method = "SmartMet::Plugin::WFS::StoredQuery::extract_xml_parameters";

    query.params = std::make_shared<bw::RequestParameterMap>(config.use_case_sensitive_params());
    query.orig_params = query.params;
    query.skipped_params.clear();

    std::multiset<std::string> param_name_set;
    std::set<std::string> forbidden;

    std::vector<xercesc::DOMElement*> param_elements =
        bwx::get_child_elements(query_root, WFS_NAMESPACE_URI, "Parameter");

    const auto& param_desc_map = config.get_param_descriptions();

    for (const xercesc::DOMElement* element : param_elements)
    {
      const std::string& param_name = bwx::get_mandatory_attr(*element, WFS_NAMESPACE_URI, "name");

      const auto* param_desc = config.get_param_desc(param_name);
      if (param_desc == nullptr)
      {
        /* Skip unknown parameters (required to support GetFeatureById) */
        /* Save skipped parameters information however for logging purposes */
        query.skipped_params.push_back(bwx::xml2string(element));
      }
      else
      {
        // The occurrences and conflicts are checked using the configured name, since the request
        // may spell the name differently when the parameters are not case sensitive
        const std::string& desc_name = param_desc->name;

        if (forbidden.count(Fmi::ascii_tolower_copy(desc_name)))
        {
          std::string sep = " ";
          std::ostringstream msg;
          msg << method << ": stored query parameter '" << param_name << "' conflicts with";
          for (const auto & it : param_desc->conflicts_with)
          {
            msg << sep << "'" << it << "'";
            sep = ", ";
          }
          Fmi::Exception exception(BCP, msg.str());
          throw exception;
        }

        for (const auto & it : param_desc->conflicts_with)
        {
          forbidden.insert(Fmi::ascii_tolower_copy(it));
        }

        check_param_max_occurs(param_name_set.count(desc_name) + 1,
                               param_desc->max_occurs,
                               "SmartMet::Plugin::WFS::StoredQuery::extract_xml_parameters",
                               param_name);

	try {
	  const auto values = param_extractor.extract_param(*element, param_desc->xml_type);

	  for (const auto& value : values)
	    {
	      value.check_limits(param_desc->lower_limit, param_desc->upper_limit);
	      query.params->insert_value(param_name, value);
	    }

	  param_name_set.insert(desc_name);
	} catch (Fmi::Exception& e) {
	  e.addDetail("Query parameter name '" + param_name + "'");
	  throw;
	}
      }
    }

    // Now verify that all mandatory parameters are specified enough times
    for (const auto& param_desc : param_desc_map)
    {
      check_param_min_occurs(param_name_set.count(param_desc.second.name),
                             param_desc.second.min_occurs,
                             "SmartMet::Plugin::WFS::StoredQuery::extract_xml_parameters",
                             param_desc.second.name);
    }
  }
  catch (...)
  {
    Fmi::Exception exception(BCP, "Operation parsing failed!", nullptr);
    if (exception.getExceptionByParameterName(WFS_EXCEPTION_CODE) == nullptr)
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
    throw exception;
  }
}

void bw::StoredQuery::dump_query_info(std::ostream& output) const
{
  try
  {
    std::ostringstream msg;
    std::string sep;
    msg << "STORED QUERY: name='" << handler->get_query_name() << "', ";
    msg << "params={";

    // Collect parameter names for message
    const auto p = params->get_map(true);
    std::set<std::string> names;
    for (const auto& item : p) {
      names.insert(item.first);
    }

    for (const auto& name : names)
    {
      msg << sep << name << "=(";
      auto range = p.equal_range(name);
      for (auto it = range.first; it != range.second; ++it)
      {
        msg << '(' << it->second << ')';
      }
      msg << ')';
      sep = "; ";
    }

    msg << "}, ";
    if (not skipped_params.empty())
    {
      sep = "";
      msg << "skipped_params=(";
      for (const auto& param : skipped_params)
      {
        msg << sep << '"' << param << '"';
        sep = ", ";
      }
      msg << ')';
    }
    msg << "\n";

    output << msg.str() << std::flush;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

namespace
{
void check_param_max_occurs(int actual_count,
                            int max_occurs,
                            const std::string& location,
                            const std::string& param_name)
{
  try
  {
    if (actual_count > max_occurs)
    {
      std::ostringstream msg;
      msg << location << ": parameter '" << param_name << "' specified more than ";
      if (max_occurs == 1)
      {
        msg << "once";
      }
      else
      {
        msg << max_occurs << " times";
      }
      msg << " (found " << actual_count << " occurrences)";

      Fmi::Exception exception(BCP, msg.str());
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void check_param_min_occurs(int actual_count,
                            int min_occurs,
                            const std::string& location,
                            const std::string& param_name)
{
  try
  {
    if (actual_count < min_occurs)
    {
      std::ostringstream msg;
      msg << location << ": parameter '" << param_name << "' must be specified at least "
          << min_occurs << " times (found " << actual_count << " occurrences).";
      Fmi::Exception exception(BCP, msg.str());
      exception.addParameter(WFS_EXCEPTION_CODE, WFS_OPERATION_PARSING_FAILED);
      throw exception;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
}  // namespace

std::ostream& bw::operator<<(
    std::ostream& ost, const std::map<std::string, std::vector<SmartMet::Spine::Value> >& params)
{
  try
  {
    ost << '{';
    for (const auto& item : params)
    {
      ost << "('" << item.first << "' ==> (";
      std::copy(item.second.begin(),
                item.second.end(),
                std::ostream_iterator<SmartMet::Spine::Value>(ost));
      ost << ')';
    }
    ost << '}';
    return ost;
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
