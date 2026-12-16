// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* IRQ Lines *********************************************
 * @file irq.c
 * @author Lubrin, Clarence, U.
 * @details IRQ line helpers (stub, M0).
 */
#include "dev/irq.h"

void irq_line_init(IRQLine *line, irq_set_fn set, void *ctx, u8 irq) {
    line->set = set;
    line->ctx = ctx;
    line->irq = irq;
}
void irq_line_raise(const IRQLine *line) {
    if(line->set) line->set(line->ctx, line->irq, true);
}
void irq_line_lower(const IRQLine *line) {
    if(line->set) line->set(line->ctx, line->irq, false);
}
void irq_line_pulse(const IRQLine *line) {
    irq_line_raise(line);
    irq_line_lower(line);
}
