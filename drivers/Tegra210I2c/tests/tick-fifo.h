/* Compiled with the production transfer and the register/clock substitutes
 * in test-arb-lost.py. Each result includes all payload bytes and BusClear. */
static NTSTATUS run_page(BOOLEAN read, ULONG speed, ULONG quantum, ULONG freeze_after)
{
    TEGRA_I2C_DEVICE dev = {.PhysLow = 0x7000C000u};
    TEGRA_I2C_TARGET target = {.Address = 0x4c, .Speed = speed};
    UCHAR wanted[I2C_MAX_TRANSFER], page[I2C_MAX_TRANSFER];
    reset_bus();
    bus.batch_words = 8;
    bus.batch_us = (32u * 9u * 1000000u) / speed;
    bus.fifo_ready_ticks = read ? bus.batch_us * 10u : 0;
    bus.wake_quantum_us = quantum;
    bus.freeze_after = freeze_after;
    for (ULONG i = 0; i < sizeof(page); ++i) wanted[i] = (UCHAR)((i * 17u) ^ (i >> 7));
    memset(page, 0, sizeof(page));
    memcpy(read ? bus.wire : page, wanted, sizeof(page));
    struct MockRequest req = {.count = 1};
    req.xfers[0] = (struct MockTransfer){read ? SpbTransferDirectionFromDevice : SpbTransferDirectionToDevice,
                                        {NULL, page, sizeof(page)}, 0};
    execute(&dev, &target, &req, 1);
    if (NT_SUCCESS(req.status)) {
        assert(req.info == sizeof(page) && bus.payload_words * 4u == sizeof(page));
        assert(!memcmp(read ? page : bus.wire, wanted, sizeof(page)));
        assert(!bus.bus_clears && !dev.Timeouts);
    }
    return req.status;
}

static void test_tick_fifo(void)
{
    const ULONG speeds[] = {100000, 400000};
    const ULONG quantums[] = {1, 15625};
    for (unsigned q = 0; q < 2; ++q) {
        for (unsigned s = 0; s < 2; ++s) {
            for (unsigned read = 0; read < 2; ++read) {
                NTSTATUS status = run_page((BOOLEAN)read, speeds[s], quantums[q], 0);
                assert(status == STATUS_SUCCESS && bus.sleeps >= 127 && bus.max_sleep_us <= 100);
                if (q) {
                    assert(bus.elapsed_ticks > 869200u * 10);
                    assert(bus.total_stall_us >= 127u * 200 && bus.total_stall_us <= 128u * 200 + 50);
                }
                printf("PASS %u Hz 4096 B %s, %u us clock, %llu us elapsed, %u sleeps, payload exact\n",
                       speeds[s], read ? "read" : "write", quantums[q],
                       (unsigned long long)bus.elapsed_ticks / 10, bus.sleeps);
            }
        }
    }
    for (unsigned read = 0; read < 2; ++read) {
        assert(run_page((BOOLEAN)read, 400000, 15625, 16) == STATUS_IO_TIMEOUT);
        ULONGLONG idle = (bus.elapsed_ticks - bus.last_progress) / 10;
        assert(bus.payload_words == 16 && idle >= 869200 && idle < 869200 + 15625);
        assert(bus.bus_clears == 1);
    }
    puts("PASS mid-packet stalled RX/TX, 869200 us no-progress budget plus at most one simulated tick");
}

static void test_late_samples(void)
{
    TEGRA_I2C_DEVICE dev = {.PhysLow = 0x7000C000, .PollTimer = &default_timer};
    reset_bus();
    bus.register_clear_ticks = 20000u * 10;
    bus.wake_quantum_us = 15625;
    assert(TegraI2cWaitRegister(&dev, I2C_FIFO_CONTROL, FIFO_FLUSH_TX_RX, 0));
    assert(bus.elapsed_ticks == 31250u * 10 && bus.sleeps == 2);
    reset_bus();
    bus.preempt_after_sample = TRUE;
    assert(TegraI2cWaitRegister(&dev, I2C_FIFO_CONTROL, FIFO_FLUSH_TX_RX, 0));
    assert(!bus.sleeps && bus.elapsed_ticks == 31000u * 10);
    for (unsigned read = 0; read < 2; ++read) {
        for (unsigned late_fifo = 0; late_fifo < 2; ++late_fifo) {
            reset_bus();
            bus.wake_late_us = 52000; /* One wake past the 50,200 us deadline. */
            if (late_fifo) bus.fifo_ready_ticks = 5000u * 10;
            else bus.packet_done_ticks = 5000u * 10;
            UCHAR data = 0x23;
            NTSTATUS status = TegraI2cTransfer(&dev, 0x33, (BOOLEAN)read, &data, 1, 400000,
                                               FALSE, FALSE, NULL);
            assert(status == STATUS_SUCCESS && bus.sleeps == 1 && bus.fifo_resets == 1);
            assert(!bus.bus_clears && !dev.Timeouts);
        }
    }
    puts("PASS register clear, RX/TX FIFO and packet-done first sampled after deadline, no recovery");
}

static void test_i2c5_cold_wake(void)
{
    TEGRA_I2C_DEVICE dev = {.PhysLow = I2C5_PHYS_BASE, .PollTimer = &default_timer};
    UCHAR reg = 0x15;
    reset_bus();
    /* The 25.3 ms read sees no DONE. Preemption spans the 50.2 ms deadline,
     * and MAX77620 completes at 50.3 ms, just as the thread resumes. */
    bus.preempt_status_ticks = 25300u * 10;
    bus.packet_done_ticks = 50300u * 10;
    assert(TegraI2cTransfer(&dev, 0x3c, FALSE, &reg, 1, 400000, FALSE, FALSE, NULL) == STATUS_SUCCESS);
    assert(!bus.preempt_status_ticks && bus.elapsed_ticks == bus.packet_done_ticks);
    assert(dev.Stats.WriteBytes == 1 && !dev.Timeouts && bus.fifo_resets == 1 && !bus.bus_clears);
    puts("PASS I2C5 0x3C, 25 ms preemption across deadline, PACKET_DONE on wake, STATUS_SUCCESS, Timeouts=0");

    reset_bus();
    /* A fresh sample at the deadline still sees no DONE. */
    bus.packet_done_ticks = 50200u * 10 + 1;
    assert(TegraI2cTransfer(&dev, 0x3c, FALSE, &reg, 1, 400000, FALSE, FALSE, NULL) == STATUS_IO_TIMEOUT);
    assert(bus.elapsed_ticks == 50200u * 10 && dev.Timeouts == 1 && dev.LastAddress == 0x3c);
    assert(!dev.LastError && !dev.Errors && !dev.Nacks && !dev.ArbLostRetries);
    assert(dev.Stats.WriteBytes == 1 && bus.fifo_resets == 2 && !bus.bus_clears);
    puts("PASS I2C5 0x3C, 50200 us without DONE, STATUS_IO_TIMEOUT, Timeouts=1, BusClear=0");
}

static void test_timer_lifetime(void)
{
    TEGRA_I2C_DEVICE dev = {0};
    reset_bus();
    bus.gate_timeout = TRUE;
    assert(TegraI2cConfigureController(&dev, 1) == STATUS_IO_TIMEOUT && !bus.allocated && !bus.gate_rels);
    bus.gate_timeout = FALSE; bus.fail_alloc = TRUE;
    assert(TegraI2cConfigureController(&dev, 1) == STATUS_INSUFFICIENT_RESOURCES && !dev.PollTimer);
    assert(!bus.allocated && bus.gate_rels == 1);
    bus.fail_alloc = FALSE; bus.fifo_flush_stuck = TRUE;
    assert(TegraI2cConfigureController(&dev, 1) == STATUS_IO_TIMEOUT && !dev.PollTimer);
    assert(bus.allocated == 1 && bus.deleted == 1 && bus.gate_rels == 2);
    bus.fifo_flush_stuck = FALSE;
    for (unsigned n = 0; n < 2; ++n) {
        assert(TegraI2cConfigureController(&dev, 1) == STATUS_SUCCESS && dev.PollTimer);
        TegraI2cDelay(&dev, 1000);
        TegraI2cDeleteTimer(&dev);
        TegraI2cDeleteTimer(&dev);
        assert(!dev.PollTimer && bus.allocated == bus.deleted);
    }
    puts("PASS gate failure, timer allocation failure, configure rollback, reprepare and synchronized deletion");
}
