#!/bin/bash

TESTDIR=/tmp/myinit_test
CONFIG1=$TESTDIR/config1
CONFIG2=$TESTDIR/config2
LOGFILE=/tmp/myinit.log
PIDFILE=/tmp/myinit.pid
RESULT=result.txt

{
    echo "=== myinit test ==="
    echo ""

    rm -rf "$TESTDIR"
    mkdir -p "$TESTDIR"

    cp /bin/sleep "$TESTDIR/proc1"
    cp /bin/sleep "$TESTDIR/proc2"
    cp /bin/sleep "$TESTDIR/proc3"
    touch "$TESTDIR/in1" "$TESTDIR/out1" "$TESTDIR/in2" "$TESTDIR/out2" "$TESTDIR/in3" "$TESTDIR/out3"

    cat > "$CONFIG1" <<EOF
$TESTDIR/proc1 1000000 $TESTDIR/in1 $TESTDIR/out1
$TESTDIR/proc2 1000000 $TESTDIR/in2 $TESTDIR/out2
$TESTDIR/proc3 1000000 $TESTDIR/in3 $TESTDIR/out3
EOF

    cat > "$CONFIG2" <<EOF
$TESTDIR/proc1 1000000 $TESTDIR/in1 $TESTDIR/out1
EOF

    make clean && make
    if [ $? -ne 0 ]; then
        echo "Build failed"
        exit 1
    fi

    kill $(cat "$PIDFILE" 2>/dev/null) 2>/dev/null
    sleep 1

    echo "Starting myinit with config1..."
    ./myinit "$CONFIG1"
    sleep 2

    echo "Checking if 3 child processes are running..."
    PROC1_COUNT=$(pgrep -x proc1 | wc -l)
    PROC2_COUNT=$(pgrep -x proc2 | wc -l)
    PROC3_COUNT=$(pgrep -x proc3 | wc -l)
    echo "proc1: $PROC1_COUNT, proc2: $PROC2_COUNT, proc3: $PROC3_COUNT"
    if [ "$PROC1_COUNT" -eq 1 ] && [ "$PROC2_COUNT" -eq 1 ] && [ "$PROC3_COUNT" -eq 1 ]; then
        echo "PASSED: 3 children running"
    else
        echo "FAILED: expected 3 children, got proc1=$PROC1_COUNT proc2=$PROC2_COUNT proc3=$PROC3_COUNT"
    fi

    echo ""
    echo "Killing proc2..."
    pkill -x proc2
    sleep 2

    echo "Checking if proc2 restarted..."
    PROC2_COUNT=$(pgrep -x proc2 | wc -l)
    echo "proc2 count: $PROC2_COUNT"
    if [ "$PROC2_COUNT" -eq 1 ]; then
        echo "PASSED: proc2 restarted"
    else
        echo "FAILED: proc2 not restarted"
    fi

    echo ""
    echo "Replacing config with one-child config and sending SIGHUP..."
    cp "$CONFIG2" "$CONFIG1"
    MYPID=$(cat "$PIDFILE")
    kill -HUP "$MYPID"
    sleep 3

    echo "Checking only proc1 is running..."
    PROC1_COUNT=$(pgrep -x proc1 | wc -l)
    PROC2_COUNT=$(pgrep -x proc2 | wc -l)
    PROC3_COUNT=$(pgrep -x proc3 | wc -l)
    echo "proc1=$PROC1_COUNT proc2=$PROC2_COUNT proc3=$PROC3_COUNT"
    if [ "$PROC1_COUNT" -eq 1 ] && [ "$PROC2_COUNT" -eq 0 ] && [ "$PROC3_COUNT" -eq 0 ]; then
        echo "PASSED: only proc1 running after SIGHUP"
    else
        echo "FAILED"
    fi

    echo ""
    echo "=== Log file analysis ==="
    if [ -f "$LOGFILE" ]; then
        cat "$LOGFILE"
        echo ""
        if grep -q "Spawned process.*proc1" "$LOGFILE" && \
           grep -q "Spawned process.*proc2" "$LOGFILE" && \
           grep -q "Spawned process.*proc3" "$LOGFILE" && \
           grep -q "restarting" "$LOGFILE" && \
           grep -q "Received SIGHUP" "$LOGFILE"; then
            echo "PASSED: log contains expected events"
        else
            echo "FAILED: log missing expected events"
        fi
    else
        echo "FAILED: log file not found"
    fi

    kill $(cat "$PIDFILE" 2>/dev/null) 2>/dev/null

} 2>&1 | tee "$RESULT"

echo ""
echo "Results saved to $RESULT"
