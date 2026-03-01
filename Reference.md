# Zest Command Reference

## Input rules

- Command names are case-insensitive.
- Identifiers (`<id>`) are unquoted and must match:
  - start with a letter, then letters/numbers only (`[A-Za-z][A-Za-z0-9]*`)
  - examples: `a`, `User1`, `leaderboard`
  - not allowed: `1x`, `_x`, `my-key`
- Tokens (`<token>`) can be unquoted or quoted (`"..."` or `'...'`).
  - use quotes when you need spaces or punctuation
  - backslash escapes are supported inside and outside quotes

## Return values (REPL / gRPC)

- Many mutating commands return `OK`.
- Missing values return `(nil)`.
- Multi-values are rendered as:
  - lists: `["a", "b"]`
  - sets: `{"a", "b"}`
  - hashes: `{"field": "value"}`

## Piping: `|> <destination>`

Any command can be suffixed with `|> <destination>` (where `<destination>` is an identifier). If the command produces a value, Zest stores that value at `<destination>`.

Example:

```text
GET mykey |> snapshot
ZRANGE leaderboard 0 -1 WITHSCORES |> cached_leaderboard
```

## Type behavior

For collection commands (`LPUSH`, `ZADD`, `SADD`, `HSET`, `BFADD`, …), if the key already exists with a different type, Zest replaces it with an empty value of the required type (data is lost).

---

## Strings / keys

### `SET`
`SET <key:id> <value:token>`

Set `<key>` to `<value>` (stored as a “string object”, but numeric strings are also treated as integers for `INCR*`/`HINCRBY`).

Returns: `OK`

### `GET`
`GET <key:id>`

Fetch a value. For non-string values, Zest returns a rendered representation.

Returns: value, or `(nil)` if missing

### `DEL`
`DEL <key:id>`

Delete `<key>` if present.

Returns: `OK`

### `CLEAR`
`CLEAR`

Remove all keys from the local store.

Returns: `OK`

---

## Counters

### `INCR`
`INCR <key:id>`

Increment the integer value at `<key>` by 1. If `<key>` is missing, it is created with value `1`.

Returns: the new value, or `(nil)` if the existing value is not an integer

### `INCRBY`
`INCRBY <key:id> <delta:token>`

Increment by `<delta>` (signed 64-bit integer).

Returns: the new value, or `(nil)` if the existing value is not an integer

---

## Lists

### `LPUSH`
`LPUSH <key:id> <value:token> [value ...]`

Push one or more values to the left (head) of the list.

Returns: list length (integer)

### `RPUSH`
`RPUSH <key:id> <value:token> [value ...]`

Push one or more values to the right (tail) of the list.

Returns: list length (integer)

### `LPOP`
`LPOP <key:id>`

Pop and return the left-most element.

Returns: the popped value, or `(nil)` if missing/empty

### `RPOP`
`RPOP <key:id>`

Pop and return the right-most element.

Returns: the popped value, or `(nil)` if missing/empty

### `LLEN`
`LLEN <key:id>`

Return list length.

Returns: length (integer; `0` if missing)

### `LINDEX`
`LINDEX <key:id> <index:token>`

Return the element at `index`. Negative indices are supported (`-1` is last).

Returns: value, or `(nil)` if missing/out of range

### `LRANGE`
`LRANGE <key:id> <start:token> <stop:token>`

Return a slice of the list (inclusive `stop`). Negative indices are supported.

Returns: list (possibly empty)

### `LSET`
`LSET <key:id> <index:token> <value:token>`

Set the element at `index`. Negative indices are supported.

Returns: `OK` or an error if out of range

### `LREM`
`LREM <key:id> <count:token> <value:token>`

Remove occurrences of `value`.

- `count = 0`: remove all occurrences
- `count > 0`: remove up to `count` from head → tail
- `count < 0`: remove up to `|count|` from tail → head

Returns: number of removed elements

### `LTRIM`
`LTRIM <key:id> <start:token> <stop:token>`

Keep only the inclusive range `[start, stop]` and discard the rest. Negative indices are supported. If the resulting range is empty, the key is removed.

Returns: `OK`

---

## Sorted sets

Sorted sets map `member -> score` where score is a `double`.

### `ZADD`
`ZADD <key:id> [NX|XX] [GT|LT] [CH] [INCR] <score:token> <member:token> [score member ...]`

Add/update members.

Options:

- `NX`: only add new members
- `XX`: only update existing members
- `GT` / `LT`: only update if new score is greater/less than current score
- `CH`: return “changed” count (adds + score updates) instead of “added” count
- `INCR`: treat `<score>` as a delta and return the new score (only one pair is allowed)

Returns:

- without `INCR`: integer count (added or changed)
- with `INCR`: the new score, or `(nil)` if nothing was updated

### `ZREM`
`ZREM <key:id> <member:token> [member ...]`

Remove one or more members.

Returns: number of removed members

### `ZPOPMIN`
`ZPOPMIN <key:id> [count]`

Pop the lowest-scored members.

Returns: list `[member, score, member, score, ...]` (possibly empty)

### `ZPOPMAX`
`ZPOPMAX <key:id> [count]`

Pop the highest-scored members.

Returns: list `[member, score, member, score, ...]` (possibly empty)

### `ZMPOP`
`ZMPOP <numkeys:token> <key:token> [key ...] <MIN|MAX> [COUNT <count:token>]`

Pop from the first non-empty key in the provided order.

Returns:

- empty list if nothing was popped
- otherwise: `[key, member, score, member, score, ...]`

### `ZINCRBY`
`ZINCRBY <key:id> <increment:token> <member:token>`

Add `<increment>` to a member’s score (creates member if missing).

Returns: the new score

### `ZSCORE`
`ZSCORE <key:id> <member:token>`

Return a member’s score.

Returns: score, or `(nil)` if missing

### `ZMSCORE`
`ZMSCORE <key:id> <member:token> [member ...]`

Return scores for multiple members.

Returns: list of scores; missing members are returned as `"nil"`

### `ZRANK`
`ZRANK <key:id> <member:token> [WITHSCORE]`

Return the 0-based rank of `member` in ascending score order.

Returns:

- without `WITHSCORE`: rank, or `(nil)` if missing
- with `WITHSCORE`: `[rank, score]`

### `ZREVRANK`
`ZREVRANK <key:id> <member:token> [WITHSCORE]`

Like `ZRANK`, but rank in descending score order.

### `ZRANGE`
`ZRANGE <key:id> <start:token> <stop:token> [BYSCORE] [REV] [WITHSCORES] [LIMIT <offset> <count>]`

Range by rank (default) or score (`BYSCORE`). `REV` reverses ordering.

Returns: list of members, or `[member, score, ...]` with `WITHSCORES`

### `ZRANGEBYSCORE`
`ZRANGEBYSCORE <key:id> <min:token> <max:token> [WITHSCORES] [LIMIT <offset> <count>]`

Range by score.

Score bounds:

- `-inf`, `+inf`
- `(<x)` for exclusive, `[<x]` for inclusive (both are accepted)

### `ZREVRANGEBYSCORE`
`ZREVRANGEBYSCORE <key:id> <max:token> <min:token> [WITHSCORES] [LIMIT <offset> <count>]`

Reverse range by score.

### `ZREVRANGE`
`ZREVRANGE <key:id> <start:token> <stop:token> [WITHSCORES] [LIMIT <offset> <count>]`

Reverse range by rank.

### `ZCARD`
`ZCARD <key:id>`

Return cardinality.

Returns: integer (`0` if missing)

### `ZCOUNT`
`ZCOUNT <key:id> <min:token> <max:token>`

Count members with score in `[min, max]` (with the same bound rules as
`ZRANGEBYSCORE`).

Returns: integer

### `ZREMRANGEBYSCORE`
`ZREMRANGEBYSCORE <key:id> <min:token> <max:token>`

Remove members in the score range.

Returns: number removed

### `ZREMRANGEBYRANK`
`ZREMRANGEBYRANK <key:id> <start:token> <stop:token>`

Remove members in the rank range.

Returns: number removed

### `ZUNION`
`ZUNION <numkeys:token> <key:token> [key ...] [WEIGHTS <w1> ...] [AGGREGATE <SUM|MIN|MAX>] [WITHSCORES]`

Union multiple sorted sets.

Returns: list of members (sorted by score, then member), optionally with scores

### `ZINTER`
`ZINTER <numkeys:token> <key:token> [key ...] [WEIGHTS <w1> ...] [AGGREGATE <SUM|MIN|MAX>] [WITHSCORES]`

Intersection of multiple sorted sets.

### `ZDIFF`
`ZDIFF <numkeys:token> <key:token> [key ...] [WITHSCORES]`

Difference: members in the first key that do not appear in any later key.

---

## Sets

### `SADD`
`SADD <key:id> <member:token> [member ...]`

Add one or more members.

Returns: number of newly-added members

### `SREM`
`SREM <key:id> <member:token> [member ...]`

Remove one or more members.

Returns: number removed

### `SPOP`
`SPOP <key:id> [count]`

Remove and return random members.

Returns:

- without `count`: a single member or `(nil)`
- with `count`: a list of up to `count` unique members

### `SISMEMBER`
`SISMEMBER <key:id> <member:token>`

Return whether `member` exists in the set.

Returns: `1` or `0`

### `SMISMEMBER`
`SMISMEMBER <key:id> <member:token> [member ...]`

Batch membership checks.

Returns: list of `1`/`0`

### `SMEMBERS`
`SMEMBERS <key:id>`

Return members (sorted lexicographically).

Returns: list (possibly empty)

### `SCARD`
`SCARD <key:id>`

Return cardinality.

Returns: integer

### `SRANDMEMBER`
`SRANDMEMBER <key:id> [count]`

Return random members without removing them.

Returns:

- without `count`: a single member or `(nil)`
- with `count > 0`: list of up to `count` unique members
- with `count < 0`: list of `|count|` members with replacement (duplicates allowed)

### `SMOVE`
`SMOVE <source:id> <destination:id> <member:token>`

Move `member` from `source` to `destination`.

Returns: `1` if moved, `0` otherwise

### `SUNION`
`SUNION <key:id> <key:id> [key ...]`

Union.

Returns: list of members (sorted)

### `SINTER`
`SINTER <key:id> <key:id> [key ...]`

Intersection.

Returns: list of members (sorted)

### `SDIFF`
`SDIFF <key:id> <key:id> [key ...]`

Difference.

Returns: list of members (sorted)

### `SINTERCARD`
`SINTERCARD <numkeys:token> <key:token> [key ...] [LIMIT <limit:token>]`

Return the intersection cardinality (optionally capped by `LIMIT`).

Returns: integer

---

## Hashes

Hashes map `field -> string`.

### `HSET`
`HSET <key:id> <field:token> <value:token> [field value ...]`

Set one or more fields (overwrites existing).

Returns: number of newly-added fields

### `HSETNX`
`HSETNX <key:id> <field:token> <value:token>`

Set only if the field does not exist.

Returns: `1` if inserted, `0` otherwise

### `HGET`
`HGET <key:id> <field:token>`

Get a field’s value.

Returns: value, or `(nil)`

### `HMGET`
`HMGET <key:id> <field:token> [field ...]`

Batch field lookups.

Returns: list of values; missing fields are returned as `"nil"`

### `HGETALL`
`HGETALL <key:id>`

Return all fields and values (sorted by field).

Returns: `[field, value, field, value, ...]`

### `HDEL`
`HDEL <key:id> <field:token> [field ...]`

Delete one or more fields.

Returns: number removed

### `HEXISTS`
`HEXISTS <key:id> <field:token>`

Check field existence.

Returns: `1` or `0`

### `HLEN`
`HLEN <key:id>`

Return number of fields.

Returns: integer

### `HKEYS`
`HKEYS <key:id>`

Return fields (sorted).

Returns: list

### `HVALS`
`HVALS <key:id>`

Return values (sorted by field).

Returns: list

### `HINCRBY`
`HINCRBY <key:id> <field:token> <increment:token>`

Increment a field interpreted as an integer. Missing fields start at `0`.

Returns: the new value, or `(nil)` if the existing value is not an integer

### `HRANDFIELD`
`HRANDFIELD <key:id> [count] [WITHVALUES]`

Return random field(s).

- without `count`: returns one field
- with `count > 0`: returns up to `count` unique fields
- with `count < 0`: returns `|count|` fields with replacement
- `WITHVALUES` is only allowed when `count` is provided

Returns: field (single) or list (multiple); missing hash returns `(nil)` or `[]`

---

## Bloom filters

Bloom filters are probabilistic set-membership structures.

### `BFRESERVE`
`BFRESERVE <key:id> <error_rate:token> <capacity:token>`

Create/replace a bloom filter with a target false-positive rate and expected insertions.

Returns: `OK`

### `BFADD`
`BFADD <key:id> <item:token>`

Add an item (creates the filter with default parameters if missing).

Returns: `1` if the filter changed, `0` otherwise

### `BFMADD`
`BFMADD <key:id> <item:token> [item ...]`

Add multiple items.

Returns: list of `1`/`0`

### `BFEXISTS`
`BFEXISTS <key:id> <item:token>`

Membership check.

Returns: `1` (possibly present) or `0` (definitely not present)

### `BFMEXISTS`
`BFMEXISTS <key:id> <item:token> [item ...]`

Batch membership checks.

Returns: list of `1`/`0`

### `BFINFO`
`BFINFO <key:id>`

Return bloom filter stats.

Returns: `[key, value, key, value, ...]` including capacity, size, hashes, and
false-positive rate estimates

### `BFINIT`
`BFINIT <key:id> <bit_count> <hash_count> <insertions> <expected_insertions> <target_false_positive_rate> <words>`

Create/replace a bloom filter from raw state. `<words>` is a `:`-separated list of 64-bit hex values (no `0x` prefix).

Returns: `OK`
