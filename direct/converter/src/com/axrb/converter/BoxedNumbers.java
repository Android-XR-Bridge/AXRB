package com.axrb.converter;

import com.googlecode.d2j.Method;
import com.googlecode.dex2jar.ir.IrMethod;
import com.googlecode.dex2jar.ir.expr.InvokeExpr;
import com.googlecode.dex2jar.ir.expr.Local;
import com.googlecode.dex2jar.ir.expr.Value;
import com.googlecode.dex2jar.ir.expr.Value.VT;
import com.googlecode.dex2jar.ir.stmt.AssignStmt;
import com.googlecode.dex2jar.ir.stmt.Stmt;
import com.googlecode.dex2jar.ir.stmt.Stmt.ST;
import com.googlecode.dex2jar.ir.ts.AggTransformer;
import com.googlecode.dex2jar.ir.ts.Cfg;
import java.util.HashMap;
import java.util.Map;

/**
 * dex2jar's AggTransformer without its mistake. That one moves Integer.valueOf(x) and the
 * like, whose result is used at one place, to that place, also into a loop: each round then
 * got another object. This one leaves it where it was if ConstantArrays.repeats().
 */
public final class BoxedNumbers extends AggTransformer {
    @Override
    public boolean transformReportChanged(IrMethod method) {
        Map<Local, Stmt> made = new HashMap<>();
        for (Stmt s : method.stmts)
            if (s.st == ST.ASSIGN && s.getOp1().vt == VT.LOCAL && s.getOp2().vt == VT.INVOKE_STATIC && ((InvokeExpr) s.getOp2()).getName().equals("valueOf"))
                made.put((Local) s.getOp1(), s);
        if (made.isEmpty()) return super.transformReportChanged(method);
        Cfg.createCFG(method);
        Map<InvokeExpr, Method> keep = new HashMap<>();
        for (Stmt s : method.stmts) {
            Cfg.travel(s, new Cfg.TravelCallBack() {
                @Override
                public Value onAssign(Local v, AssignStmt as) {
                    return v;
                }

                @Override
                public Value onUse(Local v) {
                    Stmt at = made.get(v);
                    if (at != null && ConstantArrays.repeats(s, at)) keep.put((InvokeExpr) at.getOp2(), ((InvokeExpr) at.getOp2()).method);
                    return v;
                }
            }, false);
        }
        // It moves no call of another name.
        keep.forEach((call, valueOf) -> call.method = new Method(valueOf.getOwner(), "kept", valueOf.getParameterTypes(), valueOf.getReturnType()));
        try {
            return super.transformReportChanged(method);
        } finally {
            keep.forEach((call, valueOf) -> call.method = valueOf);
        }
    }
}
