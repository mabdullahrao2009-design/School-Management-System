// Shared Teacher portal helpers. Every teacher page loads
// api.js, auth.js, layout.js and then this file. It is self-contained
// apart from those three: admin.js is never loaded on teacher pages,
// so the small status/dialog/table helpers are mirrored here.
//
// Class-selection rule (applies on every teacher page): when the
// teacher has exactly ONE class to choose from, no class dropdown is
// rendered anywhere - the class label is shown as plain text and the
// page loads that class directly. A dropdown appears only when there
// is more than one class to choose from.
//
// All user text goes through textContent or escapeHtml - never raw
// into innerHTML. Dropdown options come from the real teacher APIs
// only; nothing is hard-coded here.

// Verify the Teacher session with the server, build the shell layout
// and return the user (null when a redirect is already happening).
async function initTeacherPage(title, activeKey) {
  const user = await requirePortalRole("Teacher");
  if (!user) return null;
  initLayout(user, title, activeKey);
  return user;
}

// Full-page error state (used when the session check itself fails).
function showTeacherPageError(error) {
  const content = document.getElementById("content");
  content.setAttribute("aria-busy", "false");
  content.innerHTML =
    '<section class="card state state--error" role="alert">' +
    "<h2>Could not load this page</h2><p>" +
    escapeHtml(error.message) +
    '</p><p><a href="/index.html">Go to login</a></p></section>';
}

// ---------- Small utilities ----------

function debounce(fn, waitMs) {
  let timer = null;
  return (...args) => {
    clearTimeout(timer);
    timer = setTimeout(() => fn(...args), waitMs || 300);
  };
}

// Build "?classId=3&date=2026-12-25" from an object, skipping empty
// values (undefined, null, "" and false).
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

// Today's date in Pakistan (UTC+5) as "YYYY-MM-DD", whatever timezone
// the teacher's browser is in. Attendance dates are Pakistan dates,
// so the date input must not default to the browser's local day.
// nowMs is only for tests; pages call pakistanToday().
function pakistanToday(nowMs) {
  const now = nowMs === undefined ? Date.now() : nowMs;
  return new Date(now + 5 * 60 * 60 * 1000).toISOString().slice(0, 10);
}

const MONTH_NAMES = [
  "Jan", "Feb", "Mar", "Apr", "May", "Jun",
  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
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

// Display label for a class from the API: prefer the ready-made
// label ("8-A"), fall back to name + section.
function classLabel(cls) {
  if (!cls) return "-";
  // Endpoints may name this label or classLabel.
  if (cls.label || cls.classLabel) return String(cls.label || cls.classLabel);
  const name = cls.name || cls.className || "";
  const section = cls.section || cls.sectionName || "";
  if (name && section) return `${name}-${section}`;
  return String(name || section || cls.id || "-");
}

// Subjects may arrive as strings or as { name } objects.
function subjectNames(subjects) {
  if (!Array.isArray(subjects)) return [];
  return subjects
    .map((subject) => {
      if (typeof subject === "string") return subject;
      return subject && (subject.name || subject.subjectName) || "";
    })
    .filter(Boolean)
    .map(String);
}

// ---------- Class selector (the one-class rule) ----------

// Pure rule, kept separate so it is easy to verify: a dropdown is
// shown only when there is more than one class to choose from.
function shouldShowClassDropdown(classes) {
  return Array.isArray(classes) && classes.length > 1;
}

// Render the class picker into `container` and return a handle:
//   { getValue(), setValue(id), select (null when no dropdown),
//     isDropdown, classes }
// - More than one class: a labelled <select> with one option per
//   class (options come from the API response passed in).
// - Exactly one class: NO select at all - the label is plain text.
// - No classes: plain text saying so; getValue() returns null.
// options: { id, label, selectedId, onChange(classId), hint,
//            emptyText, showClassTeacherBadge }
function renderClassSelector(container, classes, options) {
  const opts = options || {};
  const list = Array.isArray(classes) ? classes : [];
  const fieldId = opts.id || "teacher-class";
  const labelText = opts.label || "Class";
  container.textContent = "";

  const field = el("div", null, "field class-field");

  if (!list.length) {
    field.appendChild(el("span", labelText, "field-label"));
    field.appendChild(el("p", opts.emptyText || "No class assigned.", "class-static"));
    container.appendChild(field);
    return {
      classes: list,
      select: null,
      isDropdown: false,
      getValue: () => null,
      setValue: () => {},
    };
  }

  const wanted = opts.selectedId === undefined || opts.selectedId === null
    ? null
    : Number(opts.selectedId);
  const selected = list.some((cls) => Number(cls.id) === wanted)
    ? wanted
    : Number(list[0].id);

  if (!shouldShowClassDropdown(list)) {
    // Exactly one class: static text label, never a dropdown. The
    // page reads getValue() and loads this class directly.
    const only = list[0];
    const label = el("span", labelText, "field-label");
    label.id = `${fieldId}-label`;
    field.appendChild(label);
    const value = el("p", null, "class-static");
    value.setAttribute("aria-labelledby", label.id);
    value.appendChild(el("strong", classLabel(only)));
    if (opts.showClassTeacherBadge !== false && only.isClassTeacher) {
      value.appendChild(document.createTextNode(" "));
      value.appendChild(badge("Class Teacher", "info"));
    }
    field.appendChild(value);
    if (opts.hint) field.appendChild(el("p", opts.hint, "field-hint"));
    container.appendChild(field);
    return {
      classes: list,
      select: null,
      isDropdown: false,
      getValue: () => Number(only.id),
      setValue: () => {},
    };
  }

  const label = el("label", labelText);
  label.htmlFor = fieldId;
  field.appendChild(label);
  const select = document.createElement("select");
  select.id = fieldId;
  select.name = fieldId;
  if (opts.hint) select.setAttribute("aria-describedby", `${fieldId}-hint`);
  list.forEach((cls) => {
    const option = el("option",
      classLabel(cls) +
        (opts.showClassTeacherBadge !== false && cls.isClassTeacher
          ? " (Class Teacher)"
          : ""));
    option.value = String(cls.id);
    select.appendChild(option);
  });
  select.value = String(selected);
  if (opts.onChange) {
    select.addEventListener("change", () => opts.onChange(Number(select.value)));
  }
  field.appendChild(select);
  if (opts.hint) {
    const hint = el("p", opts.hint, "field-hint");
    hint.id = `${fieldId}-hint`;
    field.appendChild(hint);
  }
  container.appendChild(field);
  return {
    classes: list,
    select,
    isDropdown: true,
    getValue: () => (select.value ? Number(select.value) : null),
    setValue: (id) => { select.value = String(id); },
  };
}

// ---------- Attendance marks (pure helpers) ----------

function toggleStatus(status) {
  return status === "P" ? "A" : "P";
}

// Count P/A over marks: accepts ["P", "A"] or [{ status: "P" }, ...].
function attendanceCounts(marks) {
  const list = Array.isArray(marks) ? marks : [];
  let present = 0;
  let absent = 0;
  list.forEach((mark) => {
    const status = typeof mark === "string" ? mark : mark && mark.status;
    if (status === "P") present += 1;
    else if (status === "A") absent += 1;
  });
  return { present, absent, total: list.length };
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

// ---------- Badges and banners ----------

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

// ---------- Confirm dialog ----------

const dialogReturnFocus = new WeakMap();

function openDialog(dialog, focusSelector) {
  dialogReturnFocus.set(dialog, document.activeElement);
  if (!dialog.open) dialog.showModal();
  const target = (focusSelector && dialog.querySelector(focusSelector)) ||
    dialog.querySelector("input, select, textarea, button");
  if (target) target.focus();
}

function closeDialog(dialog) {
  if (dialog.open) dialog.close();
  const back = dialogReturnFocus.get(dialog);
  if (back && document.contains(back)) back.focus();
}

// Confirmation dialog on native <dialog>: focus moves in (to the
// safe Cancel button for destructive actions), Escape closes,
// focus returns to the button that opened it. Resolves true/false.
// options: { title, message, confirmLabel, cancelLabel, danger }
function confirmDialog(options) {
  return new Promise((resolve) => {
    const dialog = el("dialog", null, "teacher-dialog");
    dialog.setAttribute("aria-labelledby", "confirm-title");
    const body = el("div", null, "dialog-body");
    const heading = el("h2", options.title);
    heading.id = "confirm-title";
    body.appendChild(heading);
    body.appendChild(el("p", options.message));

    const actions = el("div", null, "dialog-actions");
    const cancel = el("button", options.cancelLabel || "Cancel", "button-secondary");
    cancel.type = "button";
    const confirm = el(
      "button",
      options.confirmLabel || "Confirm",
      options.danger ? "button-danger" : "");
    confirm.type = "button";
    actions.append(cancel, confirm);
    body.appendChild(actions);
    dialog.appendChild(body);
    document.body.appendChild(dialog);

    let settled = false;
    const finish = (result) => {
      if (settled) return;
      settled = true;
      closeDialog(dialog);
      dialog.remove();
      resolve(result);
    };
    cancel.addEventListener("click", () => finish(false));
    confirm.addEventListener("click", () => finish(true));
    dialog.addEventListener("cancel", () => finish(false)); // Escape key
    dialog.addEventListener("close", () => finish(false));

    openDialog(dialog);
    // Safe default focus: Cancel for destructive, Confirm otherwise.
    (options.danger ? cancel : confirm).focus();
  });
}

// ---------- Inline field errors ----------

// Show (or clear, with an empty message) the inline error under a
// field and keep aria-invalid in step. Input values are preserved.
function setFieldError(input, errorElement, message) {
  if (errorElement) errorElement.textContent = message || "";
  if (!input) return;
  if (message) input.setAttribute("aria-invalid", "true");
  else input.removeAttribute("aria-invalid");
}

// ---------- Table states ----------

function tableStateRow(tbody, colCount, kind, message, onRetry) {
  tbody.textContent = "";
  const row = document.createElement("tr");
  const cell = document.createElement("td");
  cell.colSpan = colCount;
  const box = el("div", null,
    `table-state${kind === "error" ? " table-state--error" : ""}`);
  box.setAttribute("role", kind === "error" ? "alert" : "status");
  box.appendChild(el("p", message));
  if (kind === "error" && onRetry) {
    const retry = el("button", "Try again", "button-secondary");
    retry.type = "button";
    retry.addEventListener("click", onRetry);
    box.appendChild(retry);
  }
  cell.appendChild(box);
  row.appendChild(cell);
  tbody.appendChild(row);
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

// ---------- Shared helpers ----------

// Subjects a teacher teaches in one class, normalised to
// { id, name, code }. String-only subjects have no id to send to the
// API, so they are skipped here (pages fall back to the subjects
// list returned by their own endpoint).
function classSubjects(cls) {
  if (!cls || !Array.isArray(cls.subjects)) return [];
  return cls.subjects
    .map((subject) => {
      if (!subject || typeof subject !== "object") return null;
      const id = subject.id ?? subject.subjectId;
      if (id === undefined || id === null) return null;
      return {
        id: Number(id),
        name: String(subject.name || subject.subjectName || id),
      };
    })
    .filter(Boolean);
}

function subjectLabel(subject) {
  if (!subject) return "-";
  return String(subject.name || subject.subjectName || "-");
}

// Fill a <select> from [{id, ...}] items. options:
// { allLabel (adds a "" option first), selectedId, labelOf(item),
//   placeholder (disabled "" option when there is no allLabel) }
function fillSelect(select, items, options) {
  const opts = options || {};
  const list = Array.isArray(items) ? items : [];
  select.textContent = "";
  if (opts.allLabel) {
    const all = el("option", opts.allLabel);
    all.value = "";
    select.appendChild(all);
  } else if (opts.placeholder) {
    const ph = el("option", opts.placeholder);
    ph.value = "";
    select.appendChild(ph);
  }
  list.forEach((item) => {
    const option = el("option", opts.labelOf ? opts.labelOf(item) : String(item.name ?? item.id));
    option.value = String(item.id);
    select.appendChild(option);
  });
  const wanted = opts.selectedId === undefined || opts.selectedId === null
    ? ""
    : String(opts.selectedId);
  select.value = [...select.options].some((o) => o.value === wanted)
    ? wanted
    : (select.options.length ? select.options[0].value : "");
  return select.value ? Number(select.value) : null;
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

// "08:30" (or "08:30:00") -> minutes since midnight, null if invalid.
function timeToMinutes(value) {
  const match = /^(\d{1,2}):(\d{2})/.exec(String(value || ""));
  if (!match) return null;
  const hours = Number(match[1]);
  const mins = Number(match[2]);
  if (hours > 23 || mins > 59) return null;
  return hours * 60 + mins;
}

function minutesToTime(total) {
  const clamped = Math.max(0, Math.min(23 * 60 + 59, Math.round(total)));
  const pad = (n) => String(n).padStart(2, "0");
  return `${pad(Math.floor(clamped / 60))}:${pad(clamped % 60)}`;
}

const WEEKDAY_NAMES = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday"];

// Client-side timetable overlap check: two entries on the same day
// whose times overlap. Returns [{ dayOfWeek, message }] in the same
// shape the server uses for warnings/clashes. Entries need
// dayOfWeek (1-5), periodNumber, startTime and endTime.
function findTimetableOverlaps(entries) {
  const list = (Array.isArray(entries) ? entries : [])
    .map((entry) => ({
      ...entry,
      start: timeToMinutes(entry.startTime),
      end: timeToMinutes(entry.endTime),
    }))
    .filter((entry) => entry.start !== null && entry.end !== null && entry.end > entry.start)
    .sort((a, b) => a.dayOfWeek - b.dayOfWeek || a.start - b.start);
  const warnings = [];
  for (let i = 0; i < list.length; i += 1) {
    for (let j = i + 1; j < list.length; j += 1) {
      const a = list[i];
      const b = list[j];
      if (a.dayOfWeek !== b.dayOfWeek) break;
      if (a.start < b.end && b.start < a.end) {
        const day = WEEKDAY_NAMES[a.dayOfWeek - 1] || `Day ${a.dayOfWeek}`;
        warnings.push({
          dayOfWeek: a.dayOfWeek,
          message: `${day}: Period ${a.periodNumber} (${minutesToTime(a.start)}-${minutesToTime(a.end)}) ` +
            `overlaps Period ${b.periodNumber} (${minutesToTime(b.start)}-${minutesToTime(b.end)}).`,
        });
      }
    }
  }
  return warnings;
}

// Disable a button while a request runs, restoring its label after.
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
