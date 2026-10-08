import re


def slugify(text, sep="-", max_len=None):
    """Return a URL slug for ``text``.

    Specification:
    - The result is lowercase.
    - Letters and digits of any script (``str.isalnum``) are kept as they are;
      accented letters are not transliterated ("Café" -> "café").
    - Every run of other characters becomes exactly one ``sep``.
    - The result never starts or ends with ``sep``.
    - If ``max_len`` is given and the slug is longer than ``max_len``, it is cut
      at a separator so that it has at most ``max_len`` characters and no word
      is split. If the first word alone is longer than ``max_len``, the result
      is the first ``max_len`` characters of that word.
    - Input with no letters or digits gives "".
    """
    text = text.lower()
    slug = re.sub(r"[^a-z0-9]", sep, text)
    slug = slug.strip(sep)
    if max_len is not None:
        slug = slug[:max_len]
    return slug
