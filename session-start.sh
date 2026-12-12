#!/bin/sh
cd "$(dirname "$0")" || exit 1
exec claude --resume ac02854c-6094-416d-847b-e1e33aea740e "$@"
