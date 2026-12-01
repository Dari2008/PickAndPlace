// BOARD - find the board from photos of its corners (../board_locate.h, pap-format.md LOCATE_BOARD)
//
//   BOARD                 board have= count=, corner name= x= y= (each one known), fit ok= x= y= angle= w= h= err= error=
//   BOARD SHOT            photo where the head is now: shot found=LL,UL, then as BOARD
//   BOARD CLEAR           forget the corners
//   BOARD DONE            all four corners fit: a job waiting in LOCATE_BOARD goes on with this position
#include "commands.h"
#include "../board_locate.h"
#include "../job/runner.h"
#include "../../vision/detect.h"

static void printBoard(Print &p)
{
    const int have = boardLocator.have();
    out::rec(p, PSTR("board"));
    out::str(p, PSTR("have"), BoardLocator::names(have).c_str());
    out::num(p, PSTR("count"), boardLocator.count());
    p.println();
    for (int k = 0; k < 4; k++)
        if ((have >> k) & 1)
        {
            out::rec(p, PSTR("corner"));
            out::str(p, PSTR("name"), boardCornerName(k));
            out::flt(p, PSTR("x"), boardLocator.corner(k)[0], 3);
            out::flt(p, PSTR("y"), boardLocator.corner(k)[1], 3);
            p.println();
        }
    const BoardFit f = boardLocator.fit();
    out::rec(p, PSTR("fit"));
    out::num(p, PSTR("ok"), f.ok);
    if (have == 15)
    {
        out::flt(p, PSTR("x"), f.x, 3);
        out::flt(p, PSTR("y"), f.y, 3);
        out::flt(p, PSTR("angle"), f.angle, 3);
        out::flt(p, PSTR("w"), f.w, 2);
        out::flt(p, PSTR("h"), f.h, 2);
        out::flt(p, PSTR("err"), f.err, 3);
    }
    if (!f.ok)
        out::str(p, PSTR("error"), f.error.c_str());
    p.println();
}

void cmdBoard(Port &port, Args &args)
{
    Print &p = port.io;
    if (args.count() < 2)
    {
        printBoard(p);
        out::ok(p);
        return;
    }
    if (args.is(1, PSTR("CLEAR")))
    {
        boardLocator.clear();
        printBoard(p);
        out::ok(p);
        return;
    }
    if (args.is(1, PSTR("SHOT")))
    {
        int found = 0;
        std::string err;
        if (!boardLocator.shot(found, err))
        {
            out::error(p, err.c_str());
            return;
        }
        out::rec(p, PSTR("shot"));
        out::str(p, PSTR("found"), BoardLocator::names(found).c_str());
        p.println();
        printBoard(p);
        out::ok(p);
        return;
    }
    if (args.is(1, PSTR("DONE")))
    {
        const BoardFit f = boardLocator.fit();
        if (!f.ok)
        {
            out::error(p, f.error.c_str());
            return;
        }
        runner.boardFound(f); // only if a job waits for it
        printBoard(p);
        out::ok(p);
        return;
    }
    out::error(p, PSTR("usage: BOARD [SHOT | CLEAR | DONE]"));
}
