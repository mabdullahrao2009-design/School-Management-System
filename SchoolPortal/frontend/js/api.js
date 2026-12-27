// Small fetch wrapper used by every portal page .
//
// - Sends the session cookie (credentials: "same-origin").
// - Keeps the CSRF token in memory (never in localStorage) and sends
//   it as the X-CSRF-Token header on POST/PUT/DELETE requests.
//   The token arrives in login and /api/auth/me responses.
// - Throws an Error with .status and .data so pages can react to
//   400/401/403/423 differently.
// - On 401 it sends the user back to the login page, except on the
//   login page itself or when the caller passes redirectOn401: false
//   (the login page checks /api/auth/me and must not loop).
let csrfToken = "";

function setCsrfToken(token) {
  csrfToken = token || "";
}

async function api(path, options = {}) {
  const method = (options.method || "GET").toUpperCase();
  const headers = { ...(options.headers || {}) };

  let body = options.body;
  // FormData (file uploads) passes through untouched: the browser
  // must set the multipart Content-Type with its boundary itself.
  // The CSRF header below is still added for FormData requests.
  const isFormData = typeof FormData !== "undefined" && body instanceof FormData;
  if (isFormData) {
    delete headers["Content-Type"];
    delete headers["content-type"];
  } else if (body !== undefined && body !== null && typeof body !== "string") {
    headers["Content-Type"] = "application/json";
    body = JSON.stringify(body);
  }
  if (method !== "GET" && method !== "HEAD" && csrfToken) {
    headers["X-CSRF-Token"] = csrfToken;
  }

  const response = await fetch(path, {
    method,
    headers,
    body,
    credentials: "same-origin",
  });

  let data = {};
  try {
    data = await response.json();
  } catch {
    // Non-JSON response: keep data empty and use the status below.
  }

  if (data && data.csrfToken) {
    setCsrfToken(data.csrfToken);
  }

  if (!response.ok) {
    const error = new Error(data.error || `Request failed (${response.status})`);
    error.status = response.status;
    error.data = data;

    const onLoginPage =
      window.location.pathname === "/" ||
      window.location.pathname.endsWith("/index.html") &&
        !/\/(admin|teacher|student)\//.test(window.location.pathname);
    if (response.status === 401 && options.redirectOn401 !== false && !onLoginPage) {
      window.location.href = "/index.html";
    }
    throw error;
  }
  return data;
}
