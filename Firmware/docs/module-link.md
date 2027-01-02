# Module link

[Home](home.md) · Reference: [Module link](reference/module-link.md)

## What it does

This board answers the module bus. Until it has an address, it listens
at `0x0A` only while the select line is low. A high select line makes
it stop listening. After it accepts an address, it keeps that address
when the select line rises.

## What it is for

The link is how this board is found among the other modules, how it
says what it is, and how it takes commands for the four solenoids.

## Finding the board

The select line is held low for 5 ms. The board starts listening at
`0x0A` on the pass that sees the line low. It stops listening when the
line goes high, for as long as it still has no address.

An address command is one byte, from `0x10` through `0x6F`. It is
accepted only while the board is listening and has not yet taken an
address. The new address is committed as the command finishes, while
the select line is still low, and the board sends no answer. A later
address command is ignored. An address outside that range, or a
command whose check does not match, leaves the board at `0x0A`.

## What it answers

Ping asks if the board is there. The answer is simply ok.

Identity reports a solenoid module, protocol version 1, board revision
1, and firmware revision 6.

The solenoid count is 4, including while a channel is pulsing and
while the startup check is still running. A solenoid read, turn-on,
or turn-off is stored or answered at once. The switches move later,
on the bank. A channel is reported on only after it is holding and
the hold has stayed clear through the settle and the confirm. Until
then, including during its pulse, and until the startup check has
classified it, the board answers that channel as busy. While any
stored power fault holds the rail off, a channel with no stored
reason answers off instead, and a turn-on is answered off without
being stored. A missing coil is answered disconnected. A stored
fault is answered fault.
The pulse timings and the check are on the
[solenoid bank](solenoid-bank.md) page.

A fault read lists one reason for each channel. A reset command
clears one channel and answers off. A check command, with an empty
payload, asks the board to look again for missing coils. The answer
is busy until the sweep that command started has finished, then ok.
A cycle read returns the hold record for one channel, and a totals
read returns the figures kept across a power cycle. Both are
described on the [solenoid current](solenoid-current.md) page. Echo
is answered as unknown. Any other command this board does not
implement is answered the same way.

A command that is the wrong size is refused. A refused address command
sends no answer and leaves the address unchanged. Other refusals send
a status.

## How a command is carried

A command is handled as it arrives. The answer is copied before that
handling returns, and the following read clocks the copy out. The bus
will wait at most 40 ms, so handling finishes inside that time. The
pulse runs later, outside that wait.

Changing address leaves the bus up. Stopping listening takes the board
off the bus.

Frame bytes, the status values, and the tests are on the
[reference](reference/module-link.md).
