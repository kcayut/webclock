package org.webclock.mobile;

import java.time.LocalDate;
import org.junit.Test;
import static org.junit.Assert.*;

public class WorkdaysTest {
    @Test public void skipsHolidaysAndUnknownDates() {
        assertFalse(Workdays.includes(LocalDate.parse("2026-12-25")));
        assertFalse(Workdays.includes(LocalDate.parse("2027-12-24")));
        assertFalse(Workdays.includes(LocalDate.parse("2028-01-03")));
        assertTrue(Workdays.includes(LocalDate.parse("2025-02-08")));
        assertTrue(Workdays.includes(LocalDate.parse("2026-12-28")));
    }
}
