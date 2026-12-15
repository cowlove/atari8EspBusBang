#ifdef CSIM
#include "csim.h"
#endif

// Screen tracking for the console stream (consoleScreen.cpp): how the
// screen moved between two snapshots. Hot (main/link.lf: noflash): from
// the PBI interrupt with core 1 serving the bus; memory only.

#include "screenScrape.h"

#include <cstring>

static bool screenRowsEqual(const AtariScreenSnapshot &left, int leftRow,
                            const AtariScreenSnapshot &right, int rightRow)
{
    return memcmp(left.cells + leftRow * AtariScreenColumns,
                  right.cells + rightRow * AtariScreenColumns,
                  AtariScreenColumns) == 0;
}

static bool screenRowIsBlank(const uint8_t *row)
{
    for (int column = 0; column < AtariScreenColumns; ++column) {
        if ((row[column] & 0x7f) != 0)
            return false;
    }
    return true;
}

AtariScreenAlignment findAtariScreenAlignment(const AtariScreenSnapshot &previous,
                                               const AtariScreenSnapshot &current)
{
    bool rowMatches[AtariScreenRows][AtariScreenRows] = {};
    int previousRowOccurrences[AtariScreenRows] = {};
    int currentRowOccurrences[AtariScreenRows] = {};
    for (int previousRow = 0; previousRow < AtariScreenRows; ++previousRow) {
        for (int currentRow = 0; currentRow < AtariScreenRows; ++currentRow) {
            rowMatches[previousRow][currentRow] =
                screenRowsEqual(previous, previousRow, current, currentRow);
            previousRowOccurrences[previousRow] +=
                screenRowsEqual(previous, previousRow, previous, currentRow);
            currentRowOccurrences[currentRow] +=
                screenRowsEqual(current, currentRow, current, previousRow);
        }
    }

    AtariScreenAlignment best{0, 0, false};
    int bestUniqueAnchors = -1;
    int bestNonblankRows = -1;
    int bestMatchedCharacters = -1;
    int bestExactRows = -1;
    const int currentCompletedRows = current.cursorRow;

    for (int shift = 0; shift < previous.cursorRow; ++shift) {
        // The cursor can't be above where the scroll moved its old row (a
        // cursor one row higher than before is common: SDX's commands
        // scroll a row ahead).
        if (current.cursorRow < previous.cursorRow - shift)
            continue;
        const int availablePreviousRows = previous.cursorRow - shift;
        const int limit = availablePreviousRows < currentCompletedRows ?
                          availablePreviousRows : currentCompletedRows;
        int matchedRows = 0;
        int matchedNonblankRows = 0;
        int matchedCharacters = 0;
        int exactRows = 0;
        int uniqueAnchors = 0;
        while (matchedRows < limit && rowMatches[shift + matchedRows][matchedRows])
            ++matchedRows;

        for (int currentRow = 0; currentRow < limit; ++currentRow) {
            const int previousRow = shift + currentRow;
            const uint8_t *previousCells =
                previous.cells + previousRow * AtariScreenColumns;
            const uint8_t *currentCells =
                current.cells + currentRow * AtariScreenColumns;
            const bool currentBlank = screenRowIsBlank(currentCells);
            const bool previousBlank = screenRowIsBlank(previousCells);

            if (currentBlank || previousBlank)
                continue;

            ++matchedNonblankRows;
            if (rowMatches[previousRow][currentRow]) {
                ++exactRows;
                if (previousRowOccurrences[previousRow] == 1 &&
                    currentRowOccurrences[currentRow] == 1)
                    ++uniqueAnchors;
            }

            for (int column = 0; column < AtariScreenColumns; ++column) {
                const uint8_t previousCharacter = previousCells[column] & 0x7f;
                const uint8_t currentCharacter = currentCells[column] & 0x7f;
                if (previousCharacter != 0 &&
                    previousCharacter == currentCharacter)
                    ++matchedCharacters;
            }
        }

        if (matchedRows == 0 || matchedNonblankRows == 0 || matchedCharacters == 0)
            continue;

        const bool distinctiveMatch = uniqueAnchors > 0 &&
            (matchedRows == 1 || matchedNonblankRows >= 2 || matchedRows >= 4);
        if (!distinctiveMatch)
            continue;

        if (matchedCharacters > bestMatchedCharacters ||
            (matchedCharacters == bestMatchedCharacters && uniqueAnchors > bestUniqueAnchors) ||
            (matchedCharacters == bestMatchedCharacters && uniqueAnchors == bestUniqueAnchors &&
             exactRows > bestExactRows) ||
            (matchedCharacters == bestMatchedCharacters && uniqueAnchors == bestUniqueAnchors &&
             exactRows == bestExactRows && matchedRows > best.matchedRows) ||
            (matchedCharacters == bestMatchedCharacters && uniqueAnchors == bestUniqueAnchors &&
             exactRows == bestExactRows && matchedRows == best.matchedRows &&
             matchedNonblankRows > bestNonblankRows) ||
            (matchedCharacters == bestMatchedCharacters && uniqueAnchors == bestUniqueAnchors &&
             exactRows == bestExactRows && matchedRows == best.matchedRows &&
             matchedNonblankRows == bestNonblankRows && shift < best.scrollRows)) {
            best = {shift, matchedRows, true};
            bestUniqueAnchors = uniqueAnchors;
            bestNonblankRows = matchedNonblankRows;
            bestMatchedCharacters = matchedCharacters;
            bestExactRows = exactRows;
        }
    }

    return best;
}

bool atariScreenNeedsFullResync(const AtariScreenSnapshot &previous,
                                const AtariScreenSnapshot &current)
{
    int changedRows = 0;
    for (int row = 0; row < AtariScreenRows; ++row) {
        if (!screenRowsEqual(previous, row, current, row))
            ++changedRows;
    }

    return current.cursorRow >= AtariScreenRows - 4 &&
           changedRows >= AtariScreenRows * 3 / 4;
}
