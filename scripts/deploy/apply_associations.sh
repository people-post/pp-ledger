#!/usr/bin/env bash
# Starts the network's apply association in every region its nodes run in, and waits for each run started here.
# Usage: scripts/deploy/apply_associations.sh <association name> <region>...   (AWS credentials from the environment)
# A run already in progress when this starts counts as earlier: the script waits for an execution newer than the
# newest one seen before its start call. Any API error, a status other than Success, or a timeout fails it.
set -euo pipefail

name="${1:?usage: $0 <association name> <region>...}"
shift
(($# > 0)) || { echo "usage: $0 <association name> <region>..." >&2; exit 2; }
timeout_s="${WAIT_TIMEOUT_SECONDS:-1500}"
failed=0

# Prints "<ExecutionId> <Status>" of the newest execution, or "none none" if there is none yet.
latest_exec() { # <region> <association id>
  local out
  out="$(aws ssm describe-association-executions --region "$1" --association-id "$2" \
    --query 'sort_by(AssociationExecutions, &CreatedTime)[-1].[ExecutionId, Status]' --output text)"
  if [[ -z "${out}" || "${out}" == "None" ]]; then
    echo "none none"
  else
    echo "${out}"
  fi
}

for region in "$@"; do
  ids="$(aws ssm list-associations --region "${region}" \
    --association-filter "key=AssociationName,value=${name}" \
    --query 'Associations[].AssociationId' --output text)"
  if [[ -z "${ids}" || "${ids}" == "None" ]]; then
    echo "::error::no association named ${name} in ${region}"
    failed=1
    continue
  fi

  declare -A before=()
  for id in ${ids}; do
    read -r exec_id _ <<< "$(latest_exec "${region}" "${id}")"
    before["${id}"]="${exec_id}"
  done

  # shellcheck disable=SC2086
  aws ssm start-associations-once --region "${region}" --association-ids ${ids}
  echo "${region}: started ${ids}"

  for id in ${ids}; do
    deadline=$((SECONDS + timeout_s))
    while :; do
      read -r exec_id status <<< "$(latest_exec "${region}" "${id}")"
      if [[ "${exec_id}" != "${before[${id}]}" && "${status}" != "Pending" && "${status}" != "InProgress" ]]; then
        break
      fi
      if ((SECONDS > deadline)); then
        status="TimedOutWaiting"
        break
      fi
      sleep 15
    done
    echo "${region} ${id} execution=${exec_id} status=${status}"
    if [[ "${status}" != "Success" ]]; then
      echo "::error::${region} ${id}: ${status}"
      failed=1
    fi
  done
  unset before
done

exit "${failed}"
