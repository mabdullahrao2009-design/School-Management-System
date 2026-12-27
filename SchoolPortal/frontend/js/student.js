// Shared Student portal helpers. Every student page loads
// api.js, auth.js, layout.js and then this file; pages that generate
// a PDF also load the vendored jsPDF files and js/pdf.js after it.
// Self-contained apart from api/auth/layout: admin.js and teacher.js
// are never loaded on student pages, so the small status/table
// helpers are mirrored here.
//
// All user text goes through textContent or escapeHtml - never raw
// into innerHTML. Nothing here is hard-coded student data; every
// value comes from the /api/student/* endpoints.
//
// The pure helpers (formatRs, formatDate, formatTimeLeft,
// buildCalendarWeeks, buildTimetableGrid, feeStatusKind) take plain
// values and return plain values so they can be unit-checked in Node.

// Verify the Student session with the server, build the shell layout
// and return the user (null when a redirect is already happening).
async function initStudentPage(title, activeKey) {
  const user = await requirePortalRole("Student");
  if (!user) return null;
  initLayout(user, title, activeKey);
  return user;
}

// Full-page error state (used when the session check itself fails).
function showStudentPageError(error) {
  const content = document.getElementById("content");
  content.setAttribute("aria-busy", "false");
  content.innerHTML =
    '<section class="card state state--error" role="alert">' +
    "<h2>Could not load this page</h2><p>" +
    escapeHtml(error.message) +
    '</p><p><a href="/index.html">Go to login</a></p></section>';
}

// ---------- Small utilities ----------

// Build "?date=2026-12-25&subjectId=3" from an object, skipping
// empty values (undefined, null, "" and false).
function buildQuery(params) {
  const search = new URLSearchParams();
  Object.entries(params || {}).forEach(([key, value]) => {
    if (value === undefined || value === null || value === "" || value === false) return;
    search.set(key, value === true ? "true" : String(value));
  });
  const text = search.toString();
  return text ? `?${text}` : "";
}

// Create an element with safe text content.
function el(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined && text !== null) node.textContent = String(text);
  if (className) node.className = className;
  return node;
}

const MONTH_NAMES = [
  "Jan", "Feb", "Mar", "Apr", "May", "Jun",
  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
];
const MONTH_NAMES_LONG = [
  "January", "February", "March", "April", "May", "June",
  "July", "August", "September", "October", "November", "December",
];
const DAY_NAMES = [
  "Sunday", "Monday", "Tuesday", "Wednesday",
  "Thursday", "Friday", "Saturday",
];

// "2026-12-25" -> "25 Dec 2026". Parsed from the string parts so no
// timezone shift can move the day.
function formatDate(value) {
  if (!value) return "-";
  const parts = String(value).slice(0, 10).split("-").map(Number);
  if (parts.length !== 3 || parts.some((part) => !part)) return String(value);
  const [year, month, day] = parts;
  if (month < 1 || month > 12) return String(value);
  return `${day} ${MONTH_NAMES[month - 1]} ${year}`;
}

// "2026-12-25" -> "Friday, 25 Dec 2026" (weekday from a UTC date, so
// it is the weekday of that calendar date everywhere).
function formatDateLong(value) {
  if (!value) return "-";
  const parts = String(value).slice(0, 10).split("-").map(Number);
  if (parts.length !== 3 || parts.some((part) => !part)) return String(value);
  const [year, month, day] = parts;
  const weekday = DAY_NAMES[new Date(Date.UTC(year, month - 1, day)).getUTCDay()];
  return `${weekday}, ${formatDate(value)}`;
}

// Money in Pakistani Rupees: 2500 -> "Rs. 2,500", 2500.5 -> "Rs. 2,500.50".
// Whole rupees show no decimals; paisa are shown only when present.
function formatRs(value) {
  const amount = Number(value);
  if (!Number.isFinite(amount)) return "Rs. 0";
  const hasPaisa = Math.round(amount * 100) % 100 !== 0;
  return `Rs. ${amount.toLocaleString("en-PK", {
    minimumFractionDigits: hasPaisa ? 2 : 0,
    maximumFractionDigits: 2,
  })}`;
}

// "5h 20m left" / "45m left" / "Expired" from a minute count.
function formatTimeLeft(minutes) {
  const total = Math.floor(Number(minutes));
  if (!Number.isFinite(total) || total <= 0) return "Expired";
  const hours = Math.floor(total / 60);
  const mins = total % 60;
  if (hours && mins) return `${hours}h ${mins}m left`;
  if (hours) return `${hours}h left`;
  return `${mins}m left`;
}

// Percentage from the API (already a number like 87.5) -> "87.5%".
// null/undefined means "nothing marked yet", shown as "-".
function formatPercentage(value) {
  if (value === null || value === undefined) return "-";
  const number = Number(value);
  if (!Number.isFinite(number)) return "-";
  return `${Math.round(number * 10) / 10}%`;
}

// Badge colour kind for a fee status. The badge always shows the
// status text itself, so colour is never the only signal.
function feeStatusKind(status) {
  if (status === "Paid") return "active";
  if (status === "Partially Paid") return "warning";
  if (status === "Unpaid") return "danger";
  return "inactive";
}

// A fee voucher is offered only while money is still owed.
function feeNeedsVoucher(status) {
  return status === "Unpaid" || status === "Partially Paid";
}

// ---------- Attendance calendar (pure) ----------

// Weekday columns are Monday..Sunday (school week first, weekend
// last). Given the API days for one month, returns an array of
// weeks; each week is 7 cells, either null (blank padding before
// the 1st / after the last day) or the day object from the API:
// { date, day, status, label, holidayTitle }.
function buildCalendarWeeks(year, month, days) {
  const list = Array.isArray(days) ? days.slice() : [];
  list.sort((a, b) => Number(a.day) - Number(b.day));
  if (!list.length) return [];
  // Weekday of the 1st from a UTC date: 0=Sunday..6=Saturday.
  // Convert to a Monday-first offset: Monday=0 .. Sunday=6.
  const firstWeekday = new Date(Date.UTC(year, month - 1, 1)).getUTCDay();
  const leadingBlanks = (firstWeekday + 6) % 7;
  const cells = [];
  for (let i = 0; i < leadingBlanks; i += 1) cells.push(null);
  list.forEach((day) => cells.push(day));
  while (cells.length % 7 !== 0) cells.push(null);
  const weeks = [];
  for (let i = 0; i < cells.length; i += 7) {
    weeks.push(cells.slice(i, i + 7));
  }
  return weeks;
}

// Move a {year, month} pair by whole months (for Prev/Next buttons).
function shiftMonth(year, month, delta) {
  const index = year * 12 + (month - 1) + delta;
  return { year: Math.floor(index / 12), month: (index % 12) + 1 };
}

function monthTitle(year, month) {
  return `${MONTH_NAMES_LONG[month - 1] || month} ${year}`;
}

// ---------- Timetable grid (pure) ----------

const WEEKDAY_NAMES = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday"];

// "08:30" (or "08:30:00") -> "08:30"; anything else is shown as-is.
function formatTime(value) {
  const match = /^(\d{1,2}):(\d{2})/.exec(String(value || ""));
  if (!match) return value ? String(value) : "-";
  return `${match[1].padStart(2, "0")}:${match[2]}`;
}

// Turn the flat API entries into a period x weekday grid:
// { periods: [{periodNumber, startTime, endTime}],
//   cell(periodNumber, dayOfWeek) -> entry | null }
// Period times come from the first entry seen for that period.
function buildTimetableGrid(entries) {
  const list = Array.isArray(entries) ? entries : [];
  const periodMap = new Map();
  const cellMap = new Map();
  list.forEach((entry) => {
    const period = Number(entry.periodNumber);
    const day = Number(entry.dayOfWeek);
    if (!Number.isFinite(period) || day < 1 || day > 5) return;
    if (!periodMap.has(period)) {
      periodMap.set(period, {
        periodNumber: period,
        startTime: entry.startTime || "",
        endTime: entry.endTime || "",
      });
    }
    cellMap.set(`${period}:${day}`, entry);
  });
  const periods = [...periodMap.values()]
    .sort((a, b) => a.periodNumber - b.periodNumber);
  return {
    periods,
    cell: (periodNumber, dayOfWeek) =>
      cellMap.get(`${periodNumber}:${dayOfWeek}`) || null,
  };
}

// ---------- Status / toast area ----------

// One status area per page, created at the top of <main> on first
// use. Success uses role=status, errors role=alert.
function showStatus(message, type) {
  let area = document.getElementById("page-status");
  if (!area) {
    area = el("div", null, "page-status");
    area.id = "page-status";
    const content = document.getElementById("content");
    content.insertBefore(area, content.firstChild);
  }
  area.className = `page-status page-status--${type === "error" ? "error" : "success"}`;
  area.setAttribute("role", type === "error" ? "alert" : "status");
  area.textContent = "";
  area.appendChild(el("span", message));
  const close = el("button", "Dismiss", "status-close");
  close.type = "button";
  close.setAttribute("aria-label", "Dismiss message");
  close.addEventListener("click", () => { area.textContent = ""; area.className = "page-status"; });
  area.appendChild(close);
  area.scrollIntoView({ block: "nearest" });
}

function showSuccess(message) { showStatus(message, "success"); }
function showError(message) { showStatus(message, "error"); }

// ---------- Badges, banners, error boxes ----------

function badge(text, kind) {
  return el("span", text, `badge badge--${kind || "info"}`);
}

// Clear message box for blocked/empty states. kind: info | warning |
// success | error. Text only - callers pass plain strings.
function banner(message, kind) {
  const box = el("div", null, `banner banner--${kind || "info"}`);
  box.setAttribute("role", kind === "error" ? "alert" : "status");
  box.appendChild(el("p", message));
  return box;
}

// Error box with a Try again button, for non-table areas.
function errorBox(message, onRetry) {
  const box = el("div", null, "banner banner--error");
  box.setAttribute("role", "alert");
  box.appendChild(el("p", message));
  if (onRetry) {
    const retry = el("button", "Try again", "button-secondary");
    retry.type = "button";
    retry.addEventListener("click", onRetry);
    box.appendChild(retry);
  }
  return box;
}

// Disable a button while work runs, restoring its label after.
function setButtonBusy(button, busy, busyText) {
  if (!button) return;
  if (busy) {
    if (button.dataset.originalText === undefined) {
      button.dataset.originalText = button.textContent;
    }
    button.disabled = true;
    if (busyText) button.textContent = busyText;
  } else {
    button.disabled = false;
    if (button.dataset.originalText !== undefined) {
      button.textContent = button.dataset.originalText;
      delete button.dataset.originalText;
    }
  }
}
