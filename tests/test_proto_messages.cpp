#include <catch2/catch_test_macros.hpp>

#include "messages.pb.h"

#include <string>

TEST_CASE("Protobuf messages round-trip through binary serialization") {
  zest::Envelope outbound;
  outbound.set_request_id(42);
  outbound.set_from("node-a");
  outbound.set_to("node-b");

  auto *append = outbound.mutable_append_entries();
  append->set_term(7);
  append->set_leader_id("node-a");
  append->set_prev_log_index(12);
  append->set_prev_log_term(6);
  append->set_leader_commit(10);

  auto *entry = append->add_entries();
  entry->set_index(13);
  entry->set_term(7);

  zest::Command command;
  command.set_type(zest::COMMAND_PUT);
  command.set_key("k");
  command.set_value("v");
  command.set_client_id("cli-1");
  command.set_seq_num(99);
  entry->set_command(command.SerializeAsString());

  std::string bytes;
  REQUIRE(outbound.SerializeToString(&bytes));

  zest::Envelope inbound;
  REQUIRE(inbound.ParseFromString(bytes));
  REQUIRE(inbound.request_id() == 42);
  REQUIRE(inbound.from() == "node-a");
  REQUIRE(inbound.to() == "node-b");
  REQUIRE(inbound.has_append_entries());
  REQUIRE(inbound.append_entries().entries_size() == 1);

  zest::Command parsed_command;
  REQUIRE(parsed_command.ParseFromString(
      inbound.append_entries().entries(0).command()));
  REQUIRE(parsed_command.type() == zest::COMMAND_PUT);
  REQUIRE(parsed_command.key() == "k");
  REQUIRE(parsed_command.value() == "v");
  REQUIRE(parsed_command.client_id() == "cli-1");
  REQUIRE(parsed_command.seq_num() == 99);
}
