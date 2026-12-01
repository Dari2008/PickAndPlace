// KEEPOUT - keep-out zones (../keepout.h)
//
//   KEEPOUT                         zone num= name= x1= y1= x2= y2= nozzle= paste= on= complete=   (heights: -50 = off)
//   KEEPOUT ADD                     new zone, off
//   KEEPOUT <n> [name= x1= y1= x2= y2= nozzle= paste= on=]
//   KEEPOUT <n> CORNER 1|2 [PASTE]  corner = where the nozzle (paste) tip is now
//   KEEPOUT <n> HERE NOZZLE|PASTE   lowest height = the height of that tip now
//   KEEPOUT <n> DELETE
#include "commands.h"
#include "../keepout.h"
#include "../nozzles.h"
#include "../settings/general_settings.h"
#include "../../octo/octopus.h"

static void printZone(Print &p, int n, const KeepoutZone &z)
{
    out::rec(p, PSTR("zone"));
    out::num(p, PSTR("num"), n);
    out::str(p, PSTR("name"), z.name.c_str());
    out::flt(p, PSTR("x1"), z.x1, 2);
    out::flt(p, PSTR("y1"), z.y1, 2);
    out::flt(p, PSTR("x2"), z.x2, 2);
    out::flt(p, PSTR("y2"), z.y2, 2);
    out::flt(p, PSTR("nozzle"), z.nozzle, 2);
    out::flt(p, PSTR("paste"), z.paste, 2);
    out::num(p, PSTR("on"), z.on);
    out::num(p, PSTR("complete"), z.complete());
    p.println();
}

void cmdKeepout(Port &port, Args &args)
{
    Print &p = port.io;
    std::vector<KeepoutZone> list = keepout.zones();
    if (args.count() < 2)
    {
        for (size_t i = 0; i < list.size(); i++)
            printZone(p, (int)i + 1, list[i]);
        out::ok(p);
        return;
    }
    if (commands::refuseIfBusy(port))
        return;
    size_t n = 0; // index
    if (args.is(1, PSTR("ADD")))
    {
        if (list.size() >= Keepout::MAX_ZONES)
        {
            out::error(p, PSTR("16 zones at most"));
            return;
        }
        KeepoutZone z;
        int num = 1;
        auto taken = [&](const std::string &s) {
            for (auto &k : list)
                if (k.name == s)
                    return true;
            return false;
        };
        while (taken("Z" + std::to_string(num)))
            num++;
        z.name = "Z" + std::to_string(num);
        list.push_back(z);
        n = list.size() - 1;
    }
    else
    {
        float v;
        if (!Args::number(args[1], v) || v < 1 || v > list.size())
        {
            out::error(p, PSTR("no such zone"));
            return;
        }
        n = (size_t)v - 1;
        if (args.is(2, PSTR("DELETE")))
        {
            list.erase(list.begin() + n);
            keepout.set(list);
            if (!keepout.save())
                out::error(p, PSTR("can't save keepout.txt"));
            else
                out::ok(p);
            return;
        }
        KeepoutZone &z = list[n];
        if (args.is(2, PSTR("CORNER")) || args.is(2, PSTR("HERE")))
        {
            octo.call("WAIT", 60000); // the joystick may still be braking
            const OctoReply r = octo.call("POS");
            const Record *pos = r.first("pos");
            if (!pos || !octo.status().homed)
            {
                out::error(p, pos ? PSTR("home first") : PSTR("motion board offline"));
                return;
            }
            const float x = pos->num("x"), y = pos->num("y"), h = pos->num("z");
            if (args.is(2, PSTR("CORNER")))
            {
                const bool paste = args.is(4, PSTR("PASTE"));
                const float tx = x + (paste ? settings.head1Offset[0] : nozzles.offsetX());
                const float ty = y + (paste ? settings.head1Offset[1] : nozzles.offsetY());
                if (!args.is(3, "1") && !args.is(3, "2"))
                {
                    out::error(p, PSTR("corner 1 or 2"));
                    return;
                }
                (args.is(3, "1") ? z.x1 : z.x2) = fmaxf(0, tx);
                (args.is(3, "1") ? z.y1 : z.y2) = fmaxf(0, ty);
            }
            else if (args.is(3, PSTR("NOZZLE")))
                z.nozzle = settings.reach(1) + nozzles.offsetZ() + h;
            else if (args.is(3, PSTR("PASTE")))
                z.paste = settings.reach(0) - h;
            else
            {
                out::error(p, PSTR("HERE NOZZLE or PASTE"));
                return;
            }
        }
        else
            for (uint8_t i = 2; i < args.count(); i++)
            {
                const std::string a = args[i];
                const size_t eq = a.find('=');
                const std::string k = a.substr(0, eq), val = eq == std::string::npos ? "" : a.substr(eq + 1);
                char *end = nullptr;
                const float f = strtof(val.c_str(), &end);
                const bool number = !val.empty() && end && !*end && std::isfinite(f);
                float *t = k == "x1" ? &z.x1 : k == "y1" ? &z.y1 : k == "x2" ? &z.x2 : k == "y2" ? &z.y2 : k == "nozzle" ? &z.nozzle : k == "paste" ? &z.paste : nullptr;
                if (k == "name" && !val.empty() && val.size() <= 15 && val.find_first_of(" \"#") == std::string::npos)
                    z.name = val;
                else if (k == "on" && number)
                    z.on = f != 0;
                else if (t && number)
                    *t = f;
                else
                {
                    out::error2(p, PSTR("bad value"), a.c_str());
                    return;
                }
            }
        z.nozzle = fmaxf(KeepoutZone::OFF, z.nozzle), z.paste = fmaxf(KeepoutZone::OFF, z.paste);
        if (z.on && !z.complete())
        {
            out::error(p, PSTR("set both corners and a height first"));
            return;
        }
    }
    keepout.set(list);
    if (!keepout.save())
    {
        out::error(p, PSTR("can't save keepout.txt"));
        return;
    }
    printZone(p, (int)n + 1, list[n]);
    out::ok(p);
}
