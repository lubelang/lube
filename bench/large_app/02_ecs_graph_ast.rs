// Heavy Large-App Benchmark 02 (Rust counterpart): Game ECS World Ticks, Dynamic Graph Rewiring & Multi-Pass AST/SSA Optimizer

#[derive(Clone, Copy)]
struct Entity {
    px: i64,
    py: i64,
    vx: i64,
    vy: i64,
    hp: i64,
    next_ent: i64,
}

#[derive(Clone, Copy)]
struct CellBucket {
    head: i64,
}

fn run_ecs_ticks(ents: &mut [Entity], grid: &mut [CellBucket], ticks: usize) -> i64 {
    let n_ent = ents.len();
    for _ in 0..ticks {
        for g in grid.iter_mut() {
            g.head = -1;
        }
        for i in 0..n_ent {
            let cx = ((ents[i].px.div_euclid(1024)) % 64) as usize;
            let cy = ((ents[i].py.div_euclid(1024)) % 64) as usize;
            let cell = cy * 64 + cx;
            ents[i].next_ent = grid[cell].head;
            grid[cell].head = i as i64;
        }
        for i in 0..n_ent {
            let x = ents[i].px;
            let y = ents[i].py;
            let cell = (((y.div_euclid(1024)) % 64) * 64 + ((x.div_euclid(1024)) % 64)) as usize;
            let mut cur = grid[cell].head;
            let mut steps = 0i64;
            let mut fx = 0i64;
            let mut fy = 0i64;
            let mut dmg = 0i64;
            while cur >= 0 && steps < 6 {
                let cu = cur as usize;
                if cu != i {
                    let dx = x - ents[cu].px;
                    let dy = y - ents[cu].py;
                    let dist2 = dx * dx + dy * dy;
                    if dist2 < 65536 {
                        fx += dx.div_euclid(16) + 1;
                        fy += dy.div_euclid(16) - 1;
                        dmg += 1;
                    }
                }
                cur = ents[cu].next_ent;
                steps += 1;
            }
            let nvx = ((ents[i].vx + fx) * 15).div_euclid(16);
            let nvy = ((ents[i].vy + fy) * 15).div_euclid(16);
            ents[i].vx = nvx;
            ents[i].vy = nvy;
            ents[i].px = (x + nvx).rem_euclid(65536);
            ents[i].py = (y + nvy).rem_euclid(65536);
            let nhp = ents[i].hp - dmg;
            ents[i].hp = if nhp > 0 { nhp } else { 500 + (i as i64 % 128) };
        }
    }

    let mut h = 0i64;
    for e in ents.iter() {
        h = (h * 131 + e.px + e.py * 3 + e.hp * 7) % 1073741824;
    }
    h
}

#[derive(Clone, Copy)]
struct Vertex {
    head: i64,
    rank: i64,
    next_rank: i64,
}

#[derive(Clone, Copy)]
struct Edge {
    dst: usize,
    w: i64,
    next_e: i64,
}

fn run_graph_engine(verts: &mut [Vertex], edges: &mut [Edge], rng_in: i64, mutations: usize, sweeps: usize) -> i64 {
    let n_verts = verts.len();
    let n_edges = edges.len();
    let mut rng = rng_in;
    for m in 0..mutations {
        rng = (rng * 1664525 + 1013904223) % 2147483648;
        let ei = ((rng / 8) as usize) % n_edges;
        let new_to = (((rng / 2048) as usize) + m) % n_verts;
        edges[ei].dst = new_to;
        edges[ei].w = ((edges[ei].w * 5 + (rng % 32)) % 64) + 1;
    }

    for _ in 0..sweeps {
        for v in verts.iter_mut() {
            v.next_rank = 150 + (v.rank / 8);
        }
        for u in 0..n_verts {
            let base_r = verts[u].rank;
            let mut cur = verts[u].head;
            while cur >= 0 {
                let cu = cur as usize;
                let dst = edges[cu].dst;
                verts[dst].next_rank += (base_r * edges[cu].w) / 256;
                cur = edges[cu].next_e;
            }
        }
        for v in verts.iter_mut() {
            v.rank = v.next_rank % 16777216;
        }
    }

    let mut gh = 0i64;
    for v in verts.iter() {
        gh = (gh * 137 + v.rank) % 1073741824;
    }
    gh
}

#[derive(Clone, Copy)]
struct IrNode {
    op: i64,
    lhs: usize,
    rhs: usize,
    val: i64,
    users: i64,
}

fn run_ast_passes(ir: &mut [IrNode], rounds: usize) -> i64 {
    let n_nodes = ir.len();
    for pass in 0..rounds {
        for i in 0..n_nodes {
            let k = ir[i].op;
            if k != 0 {
                let mut l = ir[i].lhs;
                let mut r = ir[i].rhs;
                if ir[l].op == 5 {
                    l = ir[l].lhs;
                    ir[i].lhs = l;
                }
                if ir[r].op == 5 {
                    r = ir[r].lhs;
                    ir[i].rhs = r;
                }

                if ir[l].op == 0 && ir[r].op == 0 {
                    let lv = ir[l].val;
                    let rv = ir[r].val;
                    ir[i].op = 0;
                    ir[i].val = match k {
                        1 => (lv + rv) % 65536,
                        2 => (lv * rv) % 65536,
                        3 => (lv - rv).rem_euclid(65536),
                        _ => (lv * 3 + rv * 5) % 65536,
                    };
                } else if k == 1 && ir[r].op == 0 && ir[r].val == 0 {
                    ir[i].op = 5;
                    ir[i].lhs = l;
                } else if k == 2 && ir[r].op == 0 && ir[r].val == 1 {
                    ir[i].op = 5;
                    ir[i].lhs = l;
                } else if k == 2 && ir[r].op == 0 && ir[r].val == 2 {
                    ir[i].op = 1;
                    ir[i].lhs = l;
                    ir[i].rhs = l;
                } else if k == 3 && l == r {
                    ir[i].op = 0;
                    ir[i].val = 0;
                }
            }
        }

        for i in 0..n_nodes {
            ir[i].users = if i >= n_nodes - 1024 { 1 } else { 0 };
        }
        for i in (0..n_nodes).rev() {
            let u = ir[i].users;
            if u > 0 {
                let k = ir[i].op;
                let l = ir[i].lhs;
                let r = ir[i].rhs;
                if (1..=4).contains(&k) {
                    ir[l].users += 1;
                    ir[r].users += 1;
                } else if k == 5 {
                    ir[l].users += 1;
                }
            }
        }

        let mut c = (pass * 97) % 2048;
        for _ in 0..256 {
            ir[c].op = 0;
            ir[c].val = (ir[c].val + pass as i64 + 1) % 16;
            c = (c + 13) % 2048;
        }
    }

    let mut ah = 0i64;
    for node in ir.iter() {
        if node.users > 0 {
            ah = (ah * 149 + node.op * 17 + node.val + node.users) % 1073741824;
        }
    }
    ah
}

fn main() {
    let mut ents = Vec::with_capacity(16384);
    let mut rng1 = 77123i64;
    for i in 0..16384i64 {
        rng1 = (rng1 * 1664525 + 1013904223) % 2147483648;
        let px = rng1 % 65536;
        rng1 = (rng1 * 1664525 + 1013904223) % 2147483648;
        let py = rng1 % 65536;
        let vx = ((rng1 / 32) % 32) - 15;
        let vy = ((rng1 / 1024) % 32) - 15;
        ents.push(Entity {
            px,
            py,
            vx,
            vy,
            hp: 1000 + (i % 256),
            next_ent: -1,
        });
    }
    let mut grid = vec![CellBucket { head: -1 }; 4096];

    let mut verts = vec![
        Vertex {
            head: -1,
            rank: 1000,
            next_rank: 0
        };
        32768
    ];
    let mut edges = Vec::with_capacity(131072);
    let mut rng2 = 991021i64;
    for e in 0..131072i64 {
        rng2 = (rng2 * 1664525 + 1013904223) % 2147483648;
        let u = ((rng2 / 16) % 32768) as usize;
        rng2 = (rng2 * 1664525 + 1013904223) % 2147483648;
        let v = ((rng2 / 16) % 32768) as usize;
        let w = ((rng2 / 4096) % 64) + 1;
        edges.push(Edge {
            dst: v,
            w,
            next_e: verts[u].head,
        });
        verts[u].head = e;
    }

    let mut ir = Vec::with_capacity(131072);
    let mut rng3 = 424242i64;
    for i in 0..131072i64 {
        rng3 = (rng3 * 1664525 + 1013904223) % 2147483648;
        if i < 2048 || (rng3 % 4) == 0 {
            ir.push(IrNode {
                op: 0,
                lhs: 0,
                rhs: 0,
                val: (rng3 / 256) % 32,
                users: 0,
            });
        } else {
            let op = ((rng3 / 64) % 4) + 1;
            let mut l = i - 1 - ((rng3 / 1024) % 512);
            let mut r = i - 1 - ((rng3 / 524288) % 512);
            if l < 0 {
                l = 0;
            }
            if r < 0 {
                r = 0;
            }
            ir.push(IrNode {
                op,
                lhs: l as usize,
                rhs: r as usize,
                val: 0,
                users: 0,
            });
        }
    }

    let ecs_chk = run_ecs_ticks(&mut ents, &mut grid, 150);
    let graph_chk = run_graph_engine(&mut verts, &mut edges, rng2, 200000, 25);
    let ast_chk = run_ast_passes(&mut ir, 8);
    println!("ecs_graph_ast {} {} {}", ecs_chk, graph_chk, ast_chk);
}
