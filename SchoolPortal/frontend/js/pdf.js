// Local PDF generation for the Student and Admin portals.
//
// Uses the vendored jsPDF + jsPDF-AutoTable builds in
// frontend/assets/vendor/ (see that folder's README for versions,
// sources and hashes). There is NO runtime CDN anywhere: pages load
// the two vendor files, then this file, with relative script tags.
//
// Public helpers (global functions):
//   downloadResultCardPdf(data, onError)        - result API response
//   downloadTimetablePdf(data, onError)         - timetable API response
//   downloadFeeVoucherPdf(student, fee, onError)
// onError(message) is optional; without it a plain alert is shown.
// Each returns true when the download started, false when the PDF
// libraries failed to load (the page stays usable either way).
// The build*Pdf functions return the jsPDF document instead of
// saving it, which is how the Node smoke test verifies real PDFs.
//
// The school has no configured name yet, so every document uses the
// generic header "School Management System" - never an invented
// school name, logo, address or bank detail.
//
// Urdu / non-Latin names: jsPDF's built-in Helvetica has no Urdu
// glyphs, so pdfSafeText replaces characters outside Latin-1 with
// "?" instead of crashing or corrupting the file. The web pages
// always show the real name; embedding a Unicode font is the
// future fix (see assets/vendor/README.md).

// Resolve the jsPDF constructor from the browser global the UMD
// build creates (window.jspdf.jsPDF). globalThis is used instead of
// window so this file also runs under Node for the smoke test.
function pdfJsPdfConstructor() {
  const root = typeof globalThis !== "undefined" ? globalThis : {};
  if (root.jspdf && typeof root.jspdf.jsPDF === "function") return root.jspdf.jsPDF;
  if (typeof root.jsPDF === "function") return root.jsPDF;
  return null;
}

// True only when both libraries loaded and AutoTable registered
// itself on jsPDF documents.
function pdfLibrariesReady() {
  const JsPDF = pdfJsPdfConstructor();
  if (!JsPDF) return false;
  try {
    const probe = new JsPDF({ unit: "mm", format: "a4" });
    return typeof probe.autoTable === "function";
  } catch {
    return false;
  }
}

function pdfReportError(onError, message) {
  if (typeof onError === "function") onError(message);
  else if (typeof alert === "function") alert(message);
  return false;
}

const PDF_LIBRARY_ERROR =
  "PDF download is not available because the PDF library did not load. " +
  "Please refresh the page and try again.";

// Make text safe for jsPDF's standard fonts (see header note).
// Common punctuation is mapped to ASCII; anything else outside
// Latin-1 (for example Urdu script) becomes "?".
function pdfSafeText(value) {
  return String(value ?? "")
    .replace(/[–—]/g, "-")
    .replace(/[‘’]/g, "'")
    .replace(/[“”]/g, '"')
    .replace(/≥/g, ">=")
    .replace(/≤/g, "<=")
    .replace(/[^\x20-\x7E\xA0-\xFF\n]/g, "?");
}

// "25 Dec 2026" in Pakistan time, whatever the browser timezone is.
function pdfPakistanDate(nowMs) {
  const now = nowMs === undefined ? Date.now() : nowMs;
  const parts = new Date(now + 5 * 60 * 60 * 1000).toISOString().slice(0, 10).split("-");
  const months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
  return `${Number(parts[2])} ${months[Number(parts[1]) - 1]} ${parts[0]}`;
}

// "2026-12-25" -> "25 Dec 2026" (string parts, no timezone shift).
function pdfFormatDate(value) {
  if (!value) return "-";
  const parts = String(value).slice(0, 10).split("-").map(Number);
  const months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];
  if (parts.length !== 3 || parts.some((part) => !part) || parts[1] > 12) {
    return pdfSafeText(value);
  }
  return `${parts[2]} ${months[parts[1] - 1]} ${parts[0]}`;
}

// Money: 2500 -> "Rs. 2,500" (paisa only when present).
function pdfFormatRs(value) {
  const amount = Number(value);
  if (!Number.isFinite(amount)) return "Rs. 0";
  const hasPaisa = Math.round(amount * 100) % 100 !== 0;
  return `Rs. ${amount.toLocaleString("en-PK", {
    minimumFractionDigits: hasPaisa ? 2 : 0,
    maximumFractionDigits: 2,
  })}`;
}

// Safe download file name: letters, digits, "-" and "_" only.
function pdfFileName(parts) {
  const clean = parts
    .map((part) => pdfSafeText(part).replace(/[^A-Za-z0-9]+/g, "-").replace(/^-+|-+$/g, ""))
    .filter(Boolean)
    .join("-");
  return `${clean || "document"}.pdf`;
}

const PDF_PRIMARY = [14, 124, 123];  // teal, matches --color-primary
const PDF_ACCENT = [15, 43, 70];     // deep navy, matches sidebar
const PDF_MUTED = [71, 85, 105];     // matches --color-muted-foreground
const PDF_TABLE_HEAD = {
  fillColor: PDF_PRIMARY,
  textColor: [255, 255, 255],
  fontStyle: "bold",
};
const PDF_TABLE_FOOT = {
  fillColor: [235, 238, 248],
  textColor: [30, 27, 75],
  fontStyle: "bold",
};

// Shared header: navy bar, generic system name, document title,
// generated date (Pakistan). Returns the y position below it.
function pdfHeader(doc, title, subtitle) {
  const width = doc.internal.pageSize.getWidth();
  doc.setFillColor(...PDF_PRIMARY);
  doc.rect(0, 0, width, 26, "F");
  doc.setFillColor(...PDF_ACCENT);
  doc.rect(0, 26, width, 1.6, "F");
  doc.setTextColor(255, 255, 255);
  doc.setFont("helvetica", "bold");
  doc.setFontSize(16);
  doc.text("School Management System", 14, 11);
  doc.setFontSize(12);
  doc.text(pdfSafeText(title), 14, 19);
  doc.setFont("helvetica", "normal");
  doc.setFontSize(9);
  doc.text(`Generated: ${pdfPakistanDate()}`, width - 14, 11, { align: "right" });
  if (subtitle) {
    doc.text(pdfSafeText(subtitle), width - 14, 19, { align: "right" });
  }
  doc.setTextColor(30, 27, 75);
  return 36;
}

// Footer with page number, drawn on every page by AutoTable and
// once manually for documents without a table.
function pdfFooter(doc) {
  const width = doc.internal.pageSize.getWidth();
  const height = doc.internal.pageSize.getHeight();
  doc.setFont("helvetica", "normal");
  doc.setFontSize(8);
  doc.setTextColor(...PDF_MUTED);
  doc.text("School Management System", 14, height - 10);
  doc.text(`Page ${doc.internal.getNumberOfPages()}`, width - 14, height - 10,
    { align: "right" });
  doc.setTextColor(30, 27, 75);
}

// Label/value detail lines (student name, class, ...). Returns the
// y position below the block.
function pdfDetailLines(doc, lines, startY) {
  let y = startY;
  doc.setFontSize(11);
  lines.forEach(([label, value]) => {
    doc.setFont("helvetica", "bold");
    doc.text(`${pdfSafeText(label)}:`, 14, y);
    doc.setFont("helvetica", "normal");
    doc.text(pdfSafeText(value ?? "-"), 52, y);
    y += 6.5;
  });
  return y + 2;
}

function pdfNewDocument(orientation) {
  const JsPDF = pdfJsPdfConstructor();
  if (!JsPDF) return null;
  const doc = new JsPDF({ orientation, unit: "mm", format: "a4" });
  return typeof doc.autoTable === "function" ? doc : null;
}

// ---------- Result card ----------

// data: the GET /api/student/result response.
function buildResultCardPdf(data) {
  const doc = pdfNewDocument("portrait");
  if (!doc) return null;
  const student = (data && data.student) || {};
  const term = (data && data.term) || {};
  const subjects = Array.isArray(data && data.subjects) ? data.subjects : [];
  const totals = (data && data.totals) || {};

  let y = pdfHeader(doc, "Result Card",
    term.name ? `${term.name}${term.academicYear ? ` (${term.academicYear})` : ""}` : "");
  y = pdfDetailLines(doc, [
    ["Student Name", student.fullName],
    ["Father Name", student.fatherName],
    ["Registration No.", student.registrationNumber],
    ["Class", student.classLabel],
    ["Roll Number", student.rollNumber],
    ["Exam Term", term.name
      ? `${term.name}${term.academicYear ? ` (${term.academicYear})` : ""}` : "-"],
  ], y);

  doc.autoTable({
    startY: y,
    head: [["Subject", "Total Marks", "Obtained Marks", "Quiz Marks"]],
    body: subjects.map((subject) => [
      pdfSafeText(subject.subjectName || "-"),
      String(subject.totalMarks ?? "-"),
      String(subject.obtainedMarks ?? "-"),
      subject.quizMarks === null || subject.quizMarks === undefined
        ? "-" : String(subject.quizMarks),
    ]),
    foot: [[
      "Total",
      String(totals.totalMarks ?? "-"),
      String(totals.obtainedMarks ?? "-"),
      totals.quizMarks === null || totals.quizMarks === undefined
        ? "-" : String(totals.quizMarks),
    ]],
    headStyles: PDF_TABLE_HEAD,
    footStyles: PDF_TABLE_FOOT,
    styles: { font: "helvetica", fontSize: 10, cellPadding: 2.5 },
    columnStyles: {
      1: { halign: "right" }, 2: { halign: "right" }, 3: { halign: "right" },
    },
    didDrawPage: () => pdfFooter(doc),
  });

  y = (doc.lastAutoTable ? doc.lastAutoTable.finalY : y) + 10;
  doc.setFontSize(12);
  doc.setFont("helvetica", "bold");
  const percentage = data && data.percentage !== null && data.percentage !== undefined
    ? `${Math.round(Number(data.percentage) * 10) / 10}%` : "-";
  doc.text(`Percentage: ${percentage}`, 14, y);
  doc.text(`Grade: ${pdfSafeText((data && data.grade) || "-")}`, 80, y);
  y += 9;
  doc.setFont("helvetica", "normal");
  doc.setFontSize(9);
  doc.setTextColor(...PDF_MUTED);
  doc.text("Grade scale: A+ >= 90%, A >= 80%, B >= 70%, C >= 60%, " +
    "D >= 50%, F < 50%.", 14, y);
  doc.setTextColor(30, 27, 75);
  return doc;
}

function downloadResultCardPdf(data, onError) {
  const doc = buildResultCardPdf(data);
  if (!doc) return pdfReportError(onError, PDF_LIBRARY_ERROR);
  const student = (data && data.student) || {};
  const term = (data && data.term) || {};
  doc.save(pdfFileName([
    "Result-Card", student.fullName, student.classLabel, term.name,
  ]));
  return true;
}

// ---------- Timetable ----------

// Flat entries -> period rows with a Mon-Fri cell each. Kept local
// to this file so pdf.js works on its own (student.js has the same
// logic for the web grid).
function pdfBuildTimetableGrid(entries) {
  const list = Array.isArray(entries) ? entries : [];
  const periods = new Map();
  const cells = new Map();
  list.forEach((entry) => {
    const period = Number(entry.periodNumber);
    const day = Number(entry.dayOfWeek);
    if (!Number.isFinite(period) || day < 1 || day > 5) return;
    if (!periods.has(period)) {
      periods.set(period, {
        periodNumber: period,
        startTime: entry.startTime || "",
        endTime: entry.endTime || "",
      });
    }
    cells.set(`${period}:${day}`, entry);
  });
  return {
    periods: [...periods.values()].sort((a, b) => a.periodNumber - b.periodNumber),
    cell: (period, day) => cells.get(`${period}:${day}`) || null,
  };
}

function pdfTimetableCellText(entry) {
  if (!entry) return "-";
  if (String(entry.entryType || "").toLowerCase().includes("break")) return "Break";
  const lines = [pdfSafeText(entry.subjectName || "Lesson")];
  if (entry.teacherName) lines.push(pdfSafeText(entry.teacherName));
  if (entry.room) lines.push(`Room ${pdfSafeText(entry.room)}`);
  return lines.join("\n");
}

// data: the GET /api/student/timetable response. Landscape so the
// five weekday columns have room for subject + teacher + room.
function buildTimetablePdf(data) {
  const doc = pdfNewDocument("landscape");
  if (!doc) return null;
  const classLabel = (data && data.classLabel) || "";
  const grid = pdfBuildTimetableGrid(data && data.entries);

  const y = pdfHeader(doc, "Class Timetable",
    classLabel ? `Class ${classLabel}` : "");
  doc.autoTable({
    startY: y,
    head: [["Period", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday"]],
    body: grid.periods.map((period) => {
      const time = period.startTime
        ? `\n${pdfSafeText(String(period.startTime).slice(0, 5))}` +
          (period.endTime ? `-${pdfSafeText(String(period.endTime).slice(0, 5))}` : "")
        : "";
      return [
        `Period ${period.periodNumber}${time}`,
        ...[1, 2, 3, 4, 5].map((day) =>
          pdfTimetableCellText(grid.cell(period.periodNumber, day))),
      ];
    }),
    headStyles: PDF_TABLE_HEAD,
    styles: { font: "helvetica", fontSize: 9.5, cellPadding: 2.5, valign: "top" },
    columnStyles: { 0: { cellWidth: 34, fontStyle: "bold" } },
    didDrawPage: () => pdfFooter(doc),
  });
  return doc;
}

function downloadTimetablePdf(data, onError) {
  const doc = buildTimetablePdf(data);
  if (!doc) return pdfReportError(onError, PDF_LIBRARY_ERROR);
  doc.save(pdfFileName(["Timetable", data && data.classLabel]));
  return true;
}

// ---------- Fee voucher ----------

// student: home/result student object. fee: either the home fee
// summary or one item from GET /api/student/fees - both carry
// monthLabel, amount, paid, remaining, status and dueDate.
// Days late (Pakistan date) x Rs. 50. No fine when paid in full
// or downloaded on/before the due date.
function pdfLateFine(fee) {
  const bill = fee || {};
  if (!bill.dueDate || !(Number(bill.remaining) > 0)) {
    return { days: 0, amount: 0 };
  }
  const due = Date.parse(`${String(bill.dueDate).slice(0, 10)}T00:00:00Z`);
  const todayParts = new Date(Date.now() + 5 * 60 * 60 * 1000)
    .toISOString().slice(0, 10);
  const today = Date.parse(`${todayParts}T00:00:00Z`);
  const days = Math.max(0, Math.round((today - due) / 86400000));
  return { days, amount: days * 50 };
}

function buildFeeVoucherPdf(student, fee) {
  const doc = pdfNewDocument("portrait");
  if (!doc) return null;
  const who = student || {};
  const bill = fee || {};
  const monthLabel = bill.monthLabel ||
    (bill.feeMonth && bill.feeYear ? `${bill.feeMonth}/${bill.feeYear}` : "-");

  let y = pdfHeader(doc, "Fee Voucher", monthLabel);
  y = pdfDetailLines(doc, [
    ["Student Name", who.fullName],
    ["Father Name", who.fatherName],
    ["Registration No.", who.registrationNumber],
    ["Class", who.classLabel],
    ["Roll Number", who.rollNumber],
    ["Fee Month", monthLabel],
  ], y);

  // Late fine: Rs. 50 per day after the due date, added to the
  // remaining amount when the voucher is downloaded late.
  const fine = pdfLateFine(bill);
  const payable = (Number(bill.remaining) || 0) + fine.amount;
  doc.autoTable({
    startY: y,
    head: [["Description", "Amount"]],
    body: [
      ["Total Fee", pdfFormatRs(bill.amount)],
      ["Amount Paid", pdfFormatRs(bill.paid)],
      ["Remaining Amount", pdfFormatRs(bill.remaining)],
      ...(fine.days > 0
        ? [[`Late Fine (${fine.days} day${fine.days === 1 ? "" : "s"} x Rs. 50)`,
            pdfFormatRs(fine.amount)]]
        : []),
      ["Total Payable", pdfFormatRs(payable)],
      ["Due Date", pdfFormatDate(bill.dueDate)],
      ["Status", pdfSafeText(bill.status || "-")],
    ],
    headStyles: PDF_TABLE_HEAD,
    styles: { font: "helvetica", fontSize: 11, cellPadding: 3 },
    columnStyles: { 1: { halign: "right", fontStyle: "bold" } },
    didDrawPage: () => pdfFooter(doc),
  });

  y = (doc.lastAutoTable ? doc.lastAutoTable.finalY : y) + 12;
  doc.setFont("helvetica", "normal");
  doc.setFontSize(10);
  doc.text("Note: A fine of Rs. 50 per day will be charged after " +
    "the due date.", 14, y);
  y += 6;
  doc.text("Please pay the total payable amount and keep this " +
    "voucher for your record.", 14, y);
  y += 22;
  doc.setDrawColor(...PDF_MUTED);
  doc.line(14, y, 74, y);
  doc.line(120, y, 180, y);
  doc.setFontSize(9);
  doc.setTextColor(...PDF_MUTED);
  doc.text("Received by (School Office)", 14, y + 5);
  doc.text("Date", 120, y + 5);
  doc.setTextColor(30, 27, 75);
  return doc;
}

function downloadFeeVoucherPdf(student, fee, onError) {
  const doc = buildFeeVoucherPdf(student, fee);
  if (!doc) return pdfReportError(onError, PDF_LIBRARY_ERROR);
  const monthLabel = (fee && fee.monthLabel) ||
    (fee && fee.feeMonth && fee.feeYear ? `${fee.feeMonth}-${fee.feeYear}` : "");
  doc.save(pdfFileName([
    "Fee-Voucher", student && student.fullName, monthLabel,
  ]));
  return true;
}


// ---------- Generic report (Admin reports) ----------

// title/subtitle: header text. head: array of column titles.
// rows: array of row arrays (strings/numbers). orientation:
// "portrait" (default) or "landscape" for wide reports.
// options: { foot: [..] totals row, filenameParts: [..] }
function buildReportPdf(title, subtitle, head, rows, orientation, options) {
  const doc = pdfNewDocument(orientation === "landscape" ? "landscape" : "portrait");
  if (!doc) return null;
  const opts = options || {};
  const y = pdfHeader(doc, title || "Report", subtitle || "");
  doc.autoTable({
    startY: y,
    head: [(head || []).map((cell) => pdfSafeText(cell))],
    body: (rows || []).map((row) =>
      row.map((cell) => pdfSafeText(cell === null || cell === undefined ? "-" : cell))),
    foot: opts.foot ? [opts.foot.map((cell) => pdfSafeText(cell ?? ""))] : undefined,
    headStyles: PDF_TABLE_HEAD,
    footStyles: PDF_TABLE_FOOT,
    styles: { font: "helvetica", fontSize: 9.5, cellPadding: 2.2, valign: "top" },
    didDrawPage: () => pdfFooter(doc),
  });
  return doc;
}

function downloadReportPdf(title, subtitle, head, rows, orientation, options, onError) {
  // Allow the (…, orientation, onError) call shape too.
  let opts = options;
  let errorHandler = onError;
  if (typeof options === "function") { errorHandler = options; opts = {}; }
  const doc = buildReportPdf(title, subtitle, head, rows, orientation, opts);
  if (!doc) return pdfReportError(errorHandler, PDF_LIBRARY_ERROR);
  const parts = (opts && opts.filenameParts) || [title || "Report"];
  doc.save(pdfFileName(parts));
  return true;
}

// Expose for Node smoke tests and any module-style loader; in the
// browser these are already globals from the function declarations.
if (typeof globalThis !== "undefined") {
  globalThis.downloadResultCardPdf = downloadResultCardPdf;
  globalThis.downloadTimetablePdf = downloadTimetablePdf;
  globalThis.downloadFeeVoucherPdf = downloadFeeVoucherPdf;
  globalThis.buildResultCardPdf = buildResultCardPdf;
  globalThis.buildTimetablePdf = buildTimetablePdf;
  globalThis.buildFeeVoucherPdf = buildFeeVoucherPdf;
  globalThis.pdfLateFine = pdfLateFine;
  globalThis.pdfLibrariesReady = pdfLibrariesReady;
  globalThis.buildReportPdf = buildReportPdf;
  globalThis.downloadReportPdf = downloadReportPdf;
}
