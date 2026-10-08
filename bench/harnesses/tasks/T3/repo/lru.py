class LRUCache:
    """A least-recently-used cache holding at most ``capacity`` entries.

    - ``LRUCache(capacity)``: ``capacity`` is an int >= 0; a negative capacity
      raises ``ValueError``.
    - ``get(key, default=None)``: return the value stored for ``key`` and mark
      it most recently used; return ``default`` if absent (no change then).
    - ``put(key, value)``: store ``value`` (replacing any previous value for
      ``key``) and mark ``key`` most recently used. If the cache then holds more
      than ``capacity`` entries, the least recently used entry is evicted.
      With ``capacity == 0`` nothing is ever stored.
    - ``len(cache)``: number of entries currently stored.
    - ``key in cache``: membership test that does NOT change recency.

    ``get`` and ``put`` must run in O(1) time (no scans over the entries), and
    the implementation must not use ``collections.OrderedDict`` or
    ``functools.lru_cache``.
    """

    def __init__(self, capacity):
        raise NotImplementedError

    def get(self, key, default=None):
        raise NotImplementedError

    def put(self, key, value):
        raise NotImplementedError

    def __len__(self):
        raise NotImplementedError

    def __contains__(self, key):
        raise NotImplementedError
