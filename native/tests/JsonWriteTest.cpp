#include "TestHarness.h"
#include "rpc/Json.h"
#include <cmath>
#include <limits>

using corevideo::rpc::Json;

TEST(JsonWrite, NestedValuesPreserveControlProtocolBytes) {
  const Json obj = Json::Object{
      {"a\n", Json::Array{nullptr, true, false, "", Json::Array{}, Json::Object{}}},
      {"b", std::string("\0\x01\b\f\n\r\t\\\"", 9) + "end"},
      {"c", std::string("\xc3\xa9")}};
  const auto wire = obj.stringify();
  EXPECT_EQ(wire, R"({"a\n":[null,true,false,"",[],{}],"b":"\u0000\u0001\u0008\u000c\n\r\t\\\"end","c":")"
                  "\xc3\xa9" R"("})");
  const auto parsed = Json::parse(wire);
  EXPECT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed->stringify(), wire);
}

TEST(JsonWrite, IntegersKeepFullPrecisionAndDecimalsRoundTrip) {
  const Json values = Json::Array{-0.0, -1234, 9007199254740991.0, -std::ldexp(1.0, 63),
      std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()};
  EXPECT_EQ(values.stringify(), "[0,-1234,9007199254740991,-9223372036854775808,null,null]");
  for (double number : {0.1, -1e-18, std::ldexp(1.0, 63), 30000.0/1001.0}) {
    auto parsed = Json::parse(Json(number).stringify());
    EXPECT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->asNumber(), number);
  }
}
