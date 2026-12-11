"""Synchronize edits to a live terminal line using its editing keys."""

from PyQt5.QtCore import Qt, QTextBoundaryFinder


def _characters(text):
    """Split at the same UTF-16 character boundaries used by QTextCursor."""
    data = text.encode("utf-16-le", errors="surrogatepass")
    finder = QTextBoundaryFinder(QTextBoundaryFinder.Grapheme, text)
    start = 0
    end = finder.toNextBoundary()
    while end >= 0:
        yield data[2 * start:2 * end].decode("utf-16-le", errors="surrogatepass")
        start = end
        end = finder.toNextBoundary()


def qt_text_length(text):
    return len(text.encode("utf-16-le", errors="surrogatepass")) // 2


def _index_at(characters, position):
    offset = 0
    for index, character in enumerate(characters):
        if offset >= position:
            return index
        offset += qt_text_length(character)
    return len(characters)


class TerminalLine:
    """Track the line and cursor after each successful device write."""

    def __init__(self, text, position):
        self.characters = list(_characters(text))
        self.cursor = _index_at(self.characters, position)

    def snapshot(self):
        return "".join(self.characters), qt_text_length("".join(self.characters[:self.cursor]))

    def move(self, position, send):
        return self._move(_index_at(self.characters, position), send)

    def _move(self, target, send):
        step = -1 if target < self.cursor else 1
        key = Qt.Key_Left if step < 0 else Qt.Key_Right
        while self.cursor != target:
            if not send(key, ""):
                return False
            self.cursor += step
        return True

    def replace(self, text, change_position, send):
        """Apply the edited span and leave the cursor after the insertion."""
        replacement = list(_characters(text))
        if self.characters == replacement:
            return True
        old_length, new_length = len(self.characters), len(replacement)
        limit = min(old_length, new_length)
        prefix = 0
        while prefix < limit and self.characters[prefix] == replacement[prefix]:
            prefix += 1
        suffix = 0
        while suffix < limit and self.characters[-1 - suffix] == replacement[-1 - suffix]:
            suffix += 1

        # Preserve unchanged text even when Qt reports a wider edit (for example with IME).
        # If characters repeat, use Qt's position to choose among equivalent edits.
        preserved = min(limit, prefix + suffix)
        preferred = _index_at(self.characters, change_position)
        start = min(prefix, max(preserved - suffix, preferred))
        old_end = start + old_length - preserved
        new_end = start + new_length - preserved

        backward = self.cursor == old_end and old_end > start
        if not backward and not self._move(start, send):
            return False
        key = Qt.Key_Backspace if backward else Qt.Key_Delete
        for _ in range(old_end - start):
            if not send(key, ""):
                return False
            if backward:
                self.cursor -= 1
            del self.characters[self.cursor]

        inserted = replacement[start:new_end]
        if inserted:
            if not send(0, "".join(inserted)):
                return False
            self.characters[self.cursor:self.cursor] = inserted
            self.cursor += len(inserted)
        return True
