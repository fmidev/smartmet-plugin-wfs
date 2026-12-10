#include "FeatureID.h"
#include "BStream.h"
#include <macgyver/Base64.h>
#include <macgyver/Exception.h>
#include <openssl/evp.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <sstream>
#include <utility>

using SmartMet::Plugin::WFS::FeatureID;
using SmartMet::Spine::Value;

namespace
{
constexpr std::size_t kSha1Length = 20;

// SHA1 of the magic prefix and the data with the EVP interface (SHA1_* is deprecated in OpenSSL 3)
std::string sha1_digest(const char* magic, const std::string& data)
{
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
  unsigned char md[EVP_MAX_MD_SIZE];
  unsigned int len = 0;
  if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha1(), nullptr) != 1 ||
      EVP_DigestUpdate(ctx.get(), magic, strlen(magic)) != 1 ||
      EVP_DigestUpdate(ctx.get(), data.c_str(), data.length()) != 1 ||
      EVP_DigestFinal_ex(ctx.get(), md, &len) != 1)
    throw Fmi::Exception(BCP, "SHA1 digest calculation failed");
  return {md, md + len};
}
}  // namespace

namespace bw = SmartMet::Plugin::WFS;

namespace
{
const char* magic = "SDGHWGFWLBFVLDSBVDSvdlvdNnc";
const unsigned FEATURE_ID_REVISION = 1;
}  // namespace

std::string FeatureID::prefix = "WFS-";

FeatureID::FeatureID(std::string stored_query_id,
                     const std::multimap<std::string, SmartMet::Spine::Value>& params,
                     unsigned seq_id)
    : stored_query_id(std::move(stored_query_id)), params(params), seq_id(seq_id)
{
}

FeatureID::~FeatureID() = default;

std::shared_ptr<FeatureID> FeatureID::create_from_id(const std::string& id)
{
  try
  {
    const int prefix_len = prefix.length();
    if (id.substr(0, prefix_len) != prefix)
    {
      std::ostringstream msg;
      msg << "SmartMet::Plugin::WFS::FeatureID::create_feature_id(): invalid feature id '" << id
          << "': must begin WITH '" << prefix << "'";
      throw Fmi::Exception(BCP, msg.str());
    }

    std::ostringstream tmp;
    for (char c : id.substr(4))
    {
      switch (c)
      {
        case '.':
          tmp << '+';
          break;
        case '_':
          tmp << '/';
          break;
        case '-':
          tmp << '=';
          break;
        default:
          tmp << c;
          break;
      }
    }

    std::string raw_id = Fmi::Base64::decode(tmp.str());
    if (raw_id.length() < kSha1Length + 1)
    {
      std::ostringstream msg;
      msg << "SmartMet::Plugin::WFS::FeatureID::create_feature_id(): invalid feature id '" << id
          << "': not enough data";
      throw Fmi::Exception(BCP, msg.str());
    }

    const std::string sha = raw_id.substr(0, kSha1Length);
    raw_id = raw_id.substr(kSha1Length);

    const auto result_sha = sha1_digest(magic, raw_id);
    if (result_sha != sha)
    {
      std::ostringstream msg;
      msg << "SmartMet::Plugin::WFS::FeatureID::create_feature_id(): invalid feature id '" << id
          << "': hash error";
      throw Fmi::Exception(BCP, msg.str());
    }

    bw::IBStream input(reinterpret_cast<const uint8_t*>(raw_id.c_str()), raw_id.length());

    const std::string prefix_ = input.get_string();
    if (prefix_ != "SQ")
    {
      std::ostringstream msg;
      msg << "SmartMet::Plugin::WFS::FeatureID::create_feature_id(): invalid feature ID '" << id
          << "': incorrect type";
      throw Fmi::Exception(BCP, msg.str());
    }

    unsigned revision = input.get_unsigned();
    if (revision != FEATURE_ID_REVISION)
    {
      std::ostringstream msg;
      msg << "SmartMet::Plugin::WFS::FeatureID::create_feature_id(): invalid feature ID '" << id
          << "': revision mismatch";
      throw Fmi::Exception(BCP, msg.str());
    }

    try
    {
      const std::string stored_query_id = input.get_string();
      // Sequence ID is here only to provide a way to make FeatureID unique
      // in case of several identical stored queries in the same request
      // There is no need to actually store it here
      input.get_unsigned();
      const std::multimap<std::string, SmartMet::Spine::Value> params = input.get_value_map();

      std::shared_ptr<FeatureID> result(new FeatureID(stored_query_id, params));
      return result;
    }
    catch (...)
    {
      Fmi::Exception exception(BCP, "Failed to parse feature ID!", nullptr);
      exception.addParameter("Feature ID", id);
      throw exception;
    }
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

std::string FeatureID::get_id() const
{
  try
  {
    bw::OBStream stream;
    stream.put_string("SQ");
    stream.put_unsigned(FEATURE_ID_REVISION);
    stream.put_string(stored_query_id);
    stream.put_unsigned(seq_id);
    stream.put_value_map(params);

    const std::string raw_data = stream.raw_data();
    std::string raw_id = sha1_digest(magic, raw_data);
    raw_id += raw_data;

    const std::string id = Fmi::Base64::encode(raw_id);
    std::ostringstream tmp;
    tmp << prefix;
    for (char c : id)
    {
      switch (c)
      {
        case '+':
          tmp << '.';
          break;
        case '/':
          tmp << '_';
          break;
        case '=':
          tmp << '-';
          break;
        default:
          tmp << c;
          break;
      }
    }

    return tmp.str();
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}

void FeatureID::erase_param(const std::string& name)
{
  try
  {
    params.erase(name);
  }
  catch (...)
  {
    throw Fmi::Exception::Trace(BCP, "Operation failed!");
  }
}
