#!/usr/bin/env bash
# Sends the test templates of sendgrid-dialect.md ("To confirm by test sends") through SendGrid, one email per
# case, or renders them with a local Templater in both dialects to show what each dialect expects.
#
#   sendgrid-dialect-check.sh local [URL]    render with Templater (default http://localhost:3000/render)
#   sendgrid-dialect-check.sh sendgrid       send through SendGrid; needs SENDGRID_API_KEY, SENDGRID_FROM (a
#                                            verified sender) and SENDGRID_TO
#
# The SendGrid mode creates a dynamic template, sends one email per case (subject "templater dialect check: <case>")
# and deletes the template. Compare each email's body with the local output; an email that never arrives means
# SendGrid failed the render. Record the results in sendgrid-dialect.md.
set -euo pipefail

# One template; each case renders only its own section, so a case SendGrid cannot render loses only its email.
template='{{#equals case "if-empty-object"}}{{#if o}}true{{else}}false{{/if}}{{/equals}}'
template+='{{#equals case "formatDate-seconds"}}{{formatDate t "YYYY-MM-DD HH:mm:ss"}}{{/equals}}'
template+='{{#equals case "formatDate-milliseconds"}}{{formatDate t "YYYY-MM-DD HH:mm:ss"}}{{/equals}}'
template+='{{#equals case "formatDate-numeric-string"}}{{formatDate t "YYYY-MM-DD HH:mm:ss"}}{{/equals}}'
template+='{{#equals case "length"}}{{length s}}{{/equals}}'
template+='{{#equals case "equals"}}'
template+='"1"="1.0":{{#equals "1" "1.0"}}true{{else}}false{{/equals}} '
template+='true="true":{{#equals b "true"}}true{{else}}false{{/equals}} '
template+='null="":{{#equals n ""}}true{{else}}false{{/equals}} '
template+='3!="3":{{#notEquals 3 "3"}}true{{else}}false{{/notEquals}}'
template+='{{/equals}}'
template+='{{#equals case "ordering"}}'
template+='"10">"9":{{#greaterThan "10" "9"}}true{{else}}false{{/greaterThan}} '
template+='null<1:{{#lessThan n 1}}true{{else}}false{{/lessThan}}'
template+='{{/equals}}'

# Case name, then its data.
cases=(
  'if-empty-object'           '{"o": {}}'
  'formatDate-seconds'        '{"t": 1709611629}'
  'formatDate-milliseconds'   '{"t": 1709611629123}'
  'formatDate-numeric-string' '{"t": "1709611629123"}'
  'length'                    '{"s": "a😀"}'
  'equals'                    '{"b": true, "n": null}'
  'ordering'                  '{"n": null}'
)

local_check() {
  local url=${1:-http://localhost:3000/render}
  local i name data dialect body
  for ((i = 0; i < ${#cases[@]}; i += 2)); do
    name=${cases[i]}
    data=$(jq -c --arg case "$name" '. + {case: $case}' <<<"${cases[i + 1]}")
    for dialect in handlebars sendgrid; do
      body=$(jq -n -c --arg t "$template" --arg d "$dialect" --argjson data "$data" \
        '{template: $t, dialect: $d, data: $data}')
      printf '%-26s %-10s ' "$name" "$dialect"
      curl -sS "$url" -d "$body"
      echo
    done
  done
}

sendgrid_check() {
  : "${SENDGRID_API_KEY:?set SENDGRID_API_KEY}" "${SENDGRID_FROM:?set SENDGRID_FROM}" "${SENDGRID_TO:?set SENDGRID_TO}"
  local api=https://api.sendgrid.com/v3
  sg() { curl -sS --fail-with-body -H "Authorization: Bearer $SENDGRID_API_KEY" -H 'Content-Type: application/json' "$@"; }

  local id
  id=$(sg "$api/templates" -d '{"name": "templater dialect check", "generation": "dynamic"}' | jq -r .id)
  trap 'sg -X DELETE "$api/templates/$id" >/dev/null || echo "delete template $id by hand" >&2' EXIT
  sg "$api/templates/$id/versions" -d "$(jq -n -c --arg t "$template" '{name: "v1", active: 1,
    subject: "templater dialect check: {{case}}", plain_content: $t, html_content: ("<pre>" + $t + "</pre>")}')" \
    >/dev/null

  local i name data
  for ((i = 0; i < ${#cases[@]}; i += 2)); do
    name=${cases[i]}
    data=$(jq -c --arg case "$name" '. + {case: $case}' <<<"${cases[i + 1]}")
    sg "$api/mail/send" -d "$(jq -n -c --arg id "$id" --arg from "$SENDGRID_FROM" --arg to "$SENDGRID_TO" \
      --argjson data "$data" '{template_id: $id, from: {email: $from},
        personalizations: [{to: [{email: $to}], dynamic_template_data: $data}]}')" >/dev/null
    echo "sent $name"
  done
  # Sends are queued; give SendGrid time to render them before the template goes.
  sleep 60
}

case ${1:-} in
  local) local_check "${2:-}" ;;
  sendgrid) sendgrid_check ;;
  *) sed -n '2,11p' "$0" >&2; exit 2 ;;
esac
